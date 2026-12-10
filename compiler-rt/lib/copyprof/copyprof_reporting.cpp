//===-- copyprof_reporting.cpp -------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// This file implements the reporting mechanisms for CopyProf, generating
/// reports with stack traces when unnecessary object copies are destroyed.
///
/// Two sinks: a human-readable one-block report to stderr (suppressible with
/// the `quiet` flag, kept for micro-repros), and — when `output_path` is set —
/// one versioned JSONL record per report, bracketed by header/footer records
/// (see copyprof_reporting.h for the schema). Sampling (`sample_rate`) and the
/// report cap (`max_reports`) apply to the JSONL sink only; the stderr report
/// is emitted for every candidate.
///
//===----------------------------------------------------------------------===//

#include "copyprof_reporting.h"

#include "copyprof_flags.h"
#include "copyprof_internal.h"
#include "sanitizer_common/sanitizer_atomic.h"
#include "sanitizer_common/sanitizer_common.h"
#include "sanitizer_common/sanitizer_file.h"
#include "sanitizer_common/sanitizer_libc.h"
#include "sanitizer_common/sanitizer_stacktrace.h"

namespace __copyprof {
namespace {

// Process-wide report accounting. Updated with atomics; the footer snapshots
// them at exit. Invariant: emitted + sampled_out + capped_out == candidates.
atomic_uintptr_t candidates = {0};
atomic_uintptr_t emitted = {0};
atomic_uintptr_t sampled_out = {0};
atomic_uintptr_t capped_out = {0};

// Dedicated JSONL file descriptor. Deliberately NOT the shared report_file:
// pointing the report path at the JSONL file would also redirect Printf and
// interleave the human-readable report into the machine-readable stream.
fd_t json_fd = kInvalidFd;
uptr json_fd_pid = 0;

bool FileOutputEnabled() { return flags()->output_path[0] != '\0'; }

void OpenJsonFile() {
  char path[kMaxPathLength];
  internal_snprintf(path, sizeof(path), "%s.%zu", flags()->output_path,
                    (usize)internal_getpid());
  json_fd_pid = internal_getpid();
  json_fd = OpenFile(path, WrOnly);
  if (json_fd == kInvalidFd)
    Printf("copyprof: failed to open JSONL output file %s\n", path);
}

void WriteJsonLine(const InternalScopedString &line) {
  if (json_fd == kInvalidFd)
    return;
  // After fork, the child reopens its own pid-suffixed file instead of
  // interleaving into the parent's.
  if (internal_getpid() != json_fd_pid) {
    CloseFile(json_fd);
    OpenJsonFile();
    if (json_fd == kInvalidFd)
      return;
  }
  WriteToFile(json_fd, line.data(), line.length());
}

} // namespace

void WriteReportHeader() {
  if (!FileOutputEnabled())
    return;
  OpenJsonFile();
  InternalScopedString line;
  line.AppendF("{\"schema\":%d,\"type\":\"header\",\"pid\":%zu}\n",
               kCopyProfSchemaVersion, (usize)internal_getpid());
  WriteJsonLine(line);
}

void WriteReportFooter() {
  if (!FileOutputEnabled())
    return;
  InternalScopedString line;
  line.AppendF("{\"schema\":%d,\"type\":\"footer\",\"pid\":%zu,"
               "\"candidates\":%zu,\"emitted\":%zu,"
               "\"sampled_out\":%zu,\"capped_out\":%zu}\n",
               kCopyProfSchemaVersion, (usize)internal_getpid(),
               (usize)atomic_load_relaxed(&candidates),
               (usize)atomic_load_relaxed(&emitted),
               (usize)atomic_load_relaxed(&sampled_out),
               (usize)atomic_load_relaxed(&capped_out));
  WriteJsonLine(line);
  if (json_fd != kInvalidFd) {
    CloseFile(json_fd);
    json_fd = kInvalidFd;
  }
}

// Counts a candidate for the JSONL sink and decides whether it gets a record.
static bool ClaimJsonRecord() {
  uptr seq = atomic_fetch_add(&candidates, 1, memory_order_relaxed) + 1;
  int rate = flags()->sample_rate;
  if (rate < 1)
    rate = 1;
  if (seq % (uptr)rate != 0) {
    atomic_fetch_add(&sampled_out, 1, memory_order_relaxed);
    return false;
  }
  int cap = flags()->max_reports;
  if (cap > 0 && atomic_load_relaxed(&emitted) >= (uptr)cap) {
    atomic_fetch_add(&capped_out, 1, memory_order_relaxed);
    return false;
  }
  atomic_fetch_add(&emitted, 1, memory_order_relaxed);
  return true;
}

void LogCopyProfReport(uptr pc, uptr bp, uptr obj_size,
                       const LifetimeRecord *rec, ReportPrecision precision) {
  int min_size = flags()->report_obj_size_min;
  if (min_size < 0)
    min_size = 0;
  bool did_allocate = rec && rec->num_ranges > 0;
  if (obj_size <= (uptr)min_size)
    return;
  if (flags()->must_allocate && !did_allocate)
    return;
  // Decide the JSONL record before unwinding: when the stderr sink is quiet,
  // sampled-out and capped-out candidates then never pay for a stack trace.
  bool emit = FileOutputEnabled() && ClaimJsonRecord();
  if (flags()->quiet && !emit)
    return;
  // Unwind once; both sinks share the trace.
  int max_depth = flags()->stack_depth;
  if (max_depth < 1)
    max_depth = 1;
  if (max_depth > (int)kStackTraceMax)
    max_depth = kStackTraceMax;
  UNINITIALIZED BufferedStackTrace stack_trace;
  stack_trace.Unwind(pc, bp, /*context=*/nullptr,
                     common_flags()->fast_unwind_on_fatal, (u32)max_depth);

  if (!flags()->quiet) {
    InternalScopedString output;
    output.AppendF(
        "[copyprof] Destroyed unnecessary copy amounting to %zu bytes:\n",
        (usize)obj_size);
    stack_trace.PrintTo(&output);
    Printf("%s", output.data());
  }

  if (!emit)
    return;

  uptr transitive_bytes = obj_size;
  u32 owned_allocs = 0;
  if (rec) {
    owned_allocs = rec->num_ranges;
    for (u32 i = 0; i < rec->num_ranges; ++i)
      transitive_bytes += rec->ranges[i].size;
  }
  const char *precision_str = "precise";
  if (precision == ReportPrecision::Imprecise)
    precision_str = "imprecise";
  else if (precision == ReportPrecision::Unsupported)
    precision_str = "unsupported";

  InternalScopedString line;
  line.AppendF("{\"schema\":%d,\"type\":\"report\",\"pid\":%zu,\"tid\":%zu,"
               "\"bytes\":%zu,\"did_allocate\":%s,\"transitive_bytes\":%zu,"
               "\"owned_allocs\":%u,\"creating_tid\":",
               kCopyProfSchemaVersion, (usize)internal_getpid(),
               (usize)GetTid(), (usize)obj_size,
               did_allocate ? "true" : "false", (usize)transitive_bytes,
               owned_allocs);
  if (rec)
    line.AppendF("%u", rec->creating_tid);
  else
    line.AppendF("null");
  line.AppendF(",\"precision\":\"%s\",\"desc\":", precision_str);
  const CopyProfCopyDescriptor *desc = rec ? rec->desc : nullptr;
  if (desc && desc->version == kCopyProfDescriptorVersion && desc->smf_name) {
    const char *kind_str = "unknown";
    if (desc->kind == CopyKind::CopyCtor)
      kind_str = "copy-ctor";
    else if (desc->kind == CopyKind::CopyAssign)
      kind_str = "copy-assign";
    // Linkage names are identifier characters; no JSON escaping needed.
    line.AppendF(
        "{\"version\":%u,\"kind\":\"%s\",\"size\":%llu,\"smf\":\"%s\"}",
        desc->version, kind_str, (unsigned long long)desc->obj_size,
        desc->smf_name);
  } else {
    line.AppendF("null");
  }
  line.AppendF(",\"stack\":[");
  for (u32 i = 0; i < stack_trace.size; ++i) {
    line.AppendF("%s\"0x%zx\"", i == 0 ? "" : ",", (usize)stack_trace.trace[i]);
  }
  line.AppendF("]}\n");
  WriteJsonLine(line);
}

} // namespace __copyprof
