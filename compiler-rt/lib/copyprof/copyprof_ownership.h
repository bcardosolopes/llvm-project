//===-- copyprof_ownership.h ----------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// This file declares CopyProf's ownership tracking: while a top-level copy
/// is active on a thread, heap allocations are attributed to the copy
/// destination's lifetime record and marked as copy in shadow memory. At
/// top-level destruction the owned ranges are inspected alongside the flat
/// object: any modified owned range disqualifies the report, and surviving
/// ranges contribute transitive bytes.
///
/// Lifetime protocol (all map operations are mutex-guarded):
/// - copy/ctor enter: erase any stale record for the destination address
///   (fresh storage; a lingering record belongs to a dead occupant).
/// - top-level copy exit: seal the thread's active record into the
///   process-wide table (even when empty, so cross-thread destruction of a
///   stack-only copy is still detected).
/// - top-level dtor exit: consume (+remove) the record and inspect it.
///
/// Interception contract: only C++ operator new/delete surfaces are observed
/// (see copyprof_interceptors.cpp). Direct libc malloc/calloc/realloc for
/// object storage is NOT attributed; such shapes are handled by
/// must_allocate/size gating and audit, not by the runtime.
///
//===----------------------------------------------------------------------===//

#ifndef COPYPROF_OWNERSHIP_H_
#define COPYPROF_OWNERSHIP_H_

#include "copyprof_descriptor.h"
#include "sanitizer_common/sanitizer_internal_defs.h"

namespace __copyprof {

// Inline owned-range capacity. Copies owning more ranges than this still
// report, but tagged imprecise (see overflow below).
constexpr uptr kMaxActiveRanges = 8;

struct OwnedRange {
  uptr addr = 0;
  uptr size = 0;
};

// Per-thread record of the in-progress top-level copy. Allocations made while
// copy_nesting_level > 0 append here (lock-free); sealed into the
// process-wide table at top-level copy exit.
struct ActiveCopy {
  // Descriptor of the in-progress top-level copy (null for copies entered
  // through the upstream-shaped callbacks, which carry none).
  const CopyProfCopyDescriptor *desc = nullptr;
  u32 num_ranges = 0;
  // Set when more than kMaxActiveRanges ranges were attributed; the record
  // then describes a strict subset of owned memory.
  bool overflow = false;
  OwnedRange ranges[kMaxActiveRanges];
};

// Sealed lifetime record, keyed by destination address in the process-wide
// table from top-level copy exit until top-level dtor exit.
struct LifetimeRecord {
  // Sealed descriptor pointer (points at a static constant; safe to read
  // from any thread at report time).
  const CopyProfCopyDescriptor *desc = nullptr;
  u32 creating_tid = 0;
  u32 num_ranges = 0;
  bool overflow = false;
  OwnedRange ranges[kMaxActiveRanges];
};

// Called from operator-new interceptors after a successful allocation.
// Attributes to the thread's active copy when one is in progress (and marks
// the range as copy); otherwise a no-op.
void OnAlloc(const void *p, uptr size);
// Top-level copy exit: publish the thread's active record. No-op when no
// copy is active (defensive; the caller guards on nesting level).
void SealActiveRecord();
// Any ctor/copy-ctor enter: drop stale records for fresh storage.
void EraseRecord(const void *this_ptr);
// Top-level dtor exit: take (+remove) the record. Returns false when the
// object was never copied (or its record was already consumed).
bool ConsumeRecord(const void *this_ptr, LifetimeRecord *out);
// Top-level dtor enter: copy out the record without removing it, so the
// owned-range verdict can be snapshotted while owned buffers are still
// allocated. Returns false when no record is live for this address.
bool PeekRecord(const void *this_ptr, LifetimeRecord *out);

} // namespace __copyprof

#endif // COPYPROF_OWNERSHIP_H_
