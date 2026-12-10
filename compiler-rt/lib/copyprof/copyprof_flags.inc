//===-- copyprof_flags.inc --------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// CopyProf runtime flags.
//
//===----------------------------------------------------------------------===//
#ifndef COPYPROF_FLAG
#error "Define COPYPROF_FLAG prior to including this file!"
#endif

// COPYPROF_FLAG(Type, Name, DefaultValue, Description)
// See COMMON_FLAG in sanitizer_flags.inc for more details.

COPYPROF_FLAG(const char *, output_path, "",
              "Write versioned machine-readable JSONL records to "
              "\"output_path.<pid>\". Empty disables file output; the "
              "human-readable stderr report is unaffected (see quiet).")
COPYPROF_FLAG(bool, quiet, false,
              "Suppress the human-readable stderr report. JSONL output (if "
              "output_path is set) is unaffected.")
COPYPROF_FLAG(int, max_reports, 0,
              "Maximum JSONL report records per process; 0 means unlimited. "
              "Reports past the cap are counted in the footer as capped_out.")
COPYPROF_FLAG(int, sample_rate, 1,
              "Emit one JSONL record per N candidate reports (deterministic "
              "counter-based sampling). Skipped candidates are counted in the "
              "footer as sampled_out. Values < 1 behave as 1.")
COPYPROF_FLAG(int, stack_depth, 30,
              "Maximum stack frames captured per report.")
COPYPROF_FLAG(int, report_obj_size_min, 16,
              "Minimum object size in bytes for a report to be emitted. "
              "Objects below this size are still tracked when the frontend "
              "instruments them; they are dropped at report time.")
COPYPROF_FLAG(bool, must_allocate, false,
              "Only report copies that allocated heap memory during the copy. "
              "By default stack-only copies also report (with did_allocate "
              "recorded truthfully); direct-libc allocation for object "
              "storage is not observed, so such copies never satisfy this "
              "gate (see the interception contract in copyprof_ownership.h).")
