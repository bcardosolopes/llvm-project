//===-- copyprof_ownership.cpp -------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// This file implements CopyProf's ownership tracking (see
/// copyprof_ownership.h for the protocol).
///
//===----------------------------------------------------------------------===//

#include "copyprof_ownership.h"

#include "copyprof_shadow.h"
#include "copyprof_state.h"
#include "sanitizer_common/sanitizer_common.h"
#include "sanitizer_common/sanitizer_dense_map.h"
#include "sanitizer_common/sanitizer_mutex.h"
#include "sanitizer_common/sanitizer_placement_new.h"

namespace __copyprof {
namespace {

// Process-wide sealed records, keyed by destination address. Lazily
// constructed on first use and intentionally leaked: this avoids both
// static-init-order hazards (instrumented static initializers can copy before
// any dynamic initializer runs) and use-after-destruction from exit-time
// dtors. Every access, including the null check and lazy construction, holds
// records_mu: there is deliberately no lock-free fast path (a racy read of
// `records` would publish-before-construct on weakly-ordered CPUs).
using RecordMap = DenseMap<const void *, LifetimeRecord>;
StaticSpinMutex records_mu;
RecordMap *records = nullptr;

} // namespace

void OnAlloc(const void *p, uptr size) {
  if (UNLIKELY(!p || size == 0))
    return;
  PerThreadState &st = __copyprof_state;
  if (st.copy_nesting_level == 0)
    return;
  // The new buffer belongs to the in-progress copy until proven modified.
  MarkApplicationMemory(p, size, /*is_copy=*/true);
  ActiveCopy &active = st.active_copy;
  if (active.num_ranges < kMaxActiveRanges) {
    active.ranges[active.num_ranges].addr = reinterpret_cast<uptr>(p);
    active.ranges[active.num_ranges].size = size;
    ++active.num_ranges;
  } else {
    active.overflow = true;
  }
}

void SealActiveRecord() {
  PerThreadState &st = __copyprof_state;
  if (!st.current_this_ptr)
    return;
  LifetimeRecord rec;
  rec.desc = st.active_copy.desc;
  rec.creating_tid = GetTid();
  rec.num_ranges = st.active_copy.num_ranges;
  rec.overflow = st.active_copy.overflow;
  for (u32 i = 0; i < st.active_copy.num_ranges; ++i)
    rec.ranges[i] = st.active_copy.ranges[i];
  {
    SpinMutexLock lock(&records_mu);
    if (!records) {
      // mmap, not libc malloc: our own operator-new interceptors observe
      // malloc and could run before it is usable (recursion); the table
      // itself is never attributed to a copy either way.
      void *mem = MmapOrDie(sizeof(RecordMap), "copyprof ownership table");
      records = new (mem) RecordMap();
    }
    (*records)[st.current_this_ptr] = rec;
  }
  st.active_copy = ActiveCopy();
}

void EraseRecord(const void *this_ptr) {
  if (UNLIKELY(!this_ptr))
    return;
  SpinMutexLock lock(&records_mu);
  if (records)
    records->erase(this_ptr);
}

bool ConsumeRecord(const void *this_ptr, LifetimeRecord *out) {
  if (UNLIKELY(!this_ptr || !out))
    return false;
  SpinMutexLock lock(&records_mu);
  if (!records)
    return false;
  auto *found = records->find(this_ptr);
  if (!found)
    return false;
  *out = found->getSecond();
  records->erase(this_ptr);
  return true;
}

bool PeekRecord(const void *this_ptr, LifetimeRecord *out) {
  if (UNLIKELY(!this_ptr || !out))
    return false;
  SpinMutexLock lock(&records_mu);
  if (!records)
    return false;
  auto *found = records->find(this_ptr);
  if (!found)
    return false;
  *out = found->getSecond();
  return true;
}

} // namespace __copyprof
