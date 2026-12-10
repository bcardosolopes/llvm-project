//===-- copyprof_reporting.h ----------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// This file declares the reporting interface that is used to log unnecessary
/// copies identified during object destruction.
///
/// Machine-readable schema (JSONL, schema version 1).
///
/// When the `output_path` flag is set, every emitted report is appended as one
/// JSON object per line to `<output_path>.<pid>`, bracketed by a header record
/// (written at runtime init) and a footer record (written by an exit handler;
/// absent on abnormal termination):
///
///   {"schema":1,"type":"header","pid":1234}
///   {"schema":1,"type":"report","pid":1234,"tid":1234,"bytes":80,
///    "did_allocate":true,"transitive_bytes":152,"owned_allocs":1,
///    "creating_tid":1234,"precision":"precise",
///    "desc":{"version":1,"kind":"copy-ctor","size":80,"smf":"_ZN3BigC1ERKS_"},
///    "stack":["0x55a1b2c3","0x55a1b2d0"]}
///   {"schema":1,"type":"footer","pid":1234,"candidates":10,"emitted":7,
///    "sampled_out":2,"capped_out":1}
///
/// Field notes:
/// - `stack` holds raw (unsymbolized) PCs as hex strings, innermost first.
///   Offline symbolization against the unstripped binary is the consumer's job.
/// - `transitive_bytes` is the flat `bytes` plus all still-unmodified owned
///   heap ranges; `owned_allocs` is the owned-range count. `did_allocate` is
///   whether the copy allocated (owned_allocs > 0).
/// - `creating_tid` is the thread that performed the copy, or null when the
///   destroyed object has no lifetime record (never copied under observation).
/// - `precision` is one of "precise", "imprecise", "unsupported". "imprecise"
///   marks incomplete lifetimes (owned-range overflow, cross-thread destroy);
///   "unsupported" is reserved for shapes the runtime cannot model.
/// - `desc` is the compiler-generated copy descriptor object (null when
///   the destroyed object has no lifetime record, or when the copy entered
///   through the upstream-shaped callbacks, which carry none). `kind` is
///   "copy-ctor", "copy-assign", or "unknown" (forward-compatible); `smf` is
///   the original linkage name; `size` repeats the descriptor's static size.
///   Unknown descriptor versions render as null.
/// - Footer counters: `candidates` is every reportable destruction observed;
///   `emitted + sampled_out + capped_out == candidates` always holds.
/// - Parsers must reject `schema != 1` and tolerate unknown fields.
///
//===----------------------------------------------------------------------===//

#ifndef COPYPROF_REPORTING_H_
#define COPYPROF_REPORTING_H_

#include "copyprof_ownership.h"
#include "sanitizer_common/sanitizer_common.h"

namespace __copyprof {

// Schema version emitted by this runtime. Bump when the record shape changes
// in a way old parsers must refuse.
constexpr int kCopyProfSchemaVersion = 1;

// Report precision tag. Imprecise marks incomplete lifetimes (owned-range
// overflow, cross-thread destroy); Unsupported is reserved for shapes the
// runtime cannot model. Consumers exclude non-precise records from the
// default ranked set.
enum class ReportPrecision { Precise, Imprecise, Unsupported };

// Logs one destroyed unnecessary copy: human-readable stderr block plus, when
// file output is enabled, one JSONL record. `pc` and `bp` are the program
// counter and frame pointer where the copy was destroyed, `obj_size` its flat
// size in bytes, and `rec` the consumed lifetime record (null when the object
// has none, i.e. it never copied under observation).
void LogCopyProfReport(uptr pc, uptr bp, uptr obj_size,
                       const LifetimeRecord *rec, ReportPrecision precision);

// Writes the JSONL header record. Called once at runtime init when file
// output is enabled; no-op otherwise.
void WriteReportHeader();

// Writes the JSONL footer record with final counters. Registered as an exit
// handler at runtime init when file output is enabled; no-op otherwise.
void WriteReportFooter();

} // namespace __copyprof

#endif // COPYPROF_REPORTING_H_
