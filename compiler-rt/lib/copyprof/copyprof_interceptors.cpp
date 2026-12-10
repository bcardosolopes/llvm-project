//===-- copyprof_interceptors.cpp ----------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// This file interposes the C++ operator new/delete family so CopyProf can
/// attribute heap allocations to in-progress copies (see
/// copyprof_ownership.h). Allocation is served by plain libc malloc (never by
/// a replaced allocator), so the interceptors work before runtime init and on
/// any libc (glibc, bionic) without the REAL() machinery: no INTERCEPT_FUNCTION
/// setup is needed because these are direct symbol interpositions.
///
/// Deliberately NOT intercepted here:
/// - The C malloc/calloc/realloc/free family. An observing malloc interceptor
///   would have to call REAL(malloc), which is null before interceptors are
///   initialized while libc already allocates; every other sanitizer avoids
///   this by replacing the allocator outright, which a profiler must not do.
///   Direct-libc allocation for object storage is therefore out of contract
///   (handled by must_allocate/size gating and audit).
/// - operator delete is not interposed: deallocation-side observation (free-
///   time snapshots for early-freed owned ranges) is deferred; member buffers
///   are still live at dtor-body exit, where inspection happens.
///
/// The global allocation functions are replaceable ([new.delete.single]):
/// programs may define their own, so these interpositions are weak (like
/// libc++'s own definitions). A program-provided operator new wins the link
/// and its allocations simply go unattributed; strong definitions here would
/// break the link with multiple-definition errors.
///
//===----------------------------------------------------------------------===//

#include "copyprof_ownership.h"
#include "interception/interception.h"
#include "sanitizer_common/sanitizer_common.h"
#include "sanitizer_common/sanitizer_internal_defs.h"

// uptr names the operator-new size parameter (rather than size_t, which
// sanitizer headers deliberately do not provide); the mangling is identical.
namespace std {
struct nothrow_t;
enum class align_val_t : __sanitizer::uptr;
} // namespace std

using namespace __copyprof;

extern "C" {
void *malloc(uptr size);
int posix_memalign(void **memptr, uptr alignment, uptr size);
} // extern "C"

// TODO: throw std::bad_alloc instead of dying on OOM (same standing TODO as
// LSan's operator new).
#define COPYPROF_OPERATOR_NEW_BODY(nothrow)                                    \
  void *res = malloc(size);                                                    \
  if (!nothrow && UNLIKELY(!res && size != 0)) {                               \
    Printf("copyprof: out of memory allocating %zu bytes\n", (usize)size);     \
    Die();                                                                     \
  }                                                                            \
  OnAlloc(res, size);                                                          \
  return res;

// Alignments at or below the fundamental alignment are served by plain
// malloc, like libc++/libstdc++: posix_memalign requires alignment >=
// sizeof(void*) and fails with EINVAL below that, but small align_val_t
// values are legal C++ (e.g. align 4 from a DenseMap bucket type).
#define COPYPROF_OPERATOR_NEW_BODY_ALIGN(nothrow)                              \
  void *res = nullptr;                                                         \
  if ((uptr)align <= __STDCPP_DEFAULT_NEW_ALIGNMENT__)                         \
    res = malloc(size);                                                        \
  else if (UNLIKELY(posix_memalign(&res, (uptr)align, size) != 0))             \
    res = nullptr;                                                             \
  if (!nothrow && UNLIKELY(!res && size != 0)) {                               \
    Printf("copyprof: out of memory allocating %zu bytes\n", (usize)size);     \
    Die();                                                                     \
  }                                                                            \
  OnAlloc(res, size);                                                          \
  return res;

// Weak (replaceable): a program-defined operator new must win the link;
// strong definitions here would fail with multiple-definition errors. A
// runtime linked into libc++ itself (COPYPROF_HOSTED) must instead win over
// libc++'s own weak definitions, which share its link.
#if defined(COPYPROF_HOSTED)
#define COPYPROF_OPERATOR_NEW_ATTR INTERCEPTOR_ATTRIBUTE
#else
#define COPYPROF_OPERATOR_NEW_ATTR INTERCEPTOR_ATTRIBUTE __attribute__((weak))
#endif

COPYPROF_OPERATOR_NEW_ATTR
void *operator new(uptr size) { COPYPROF_OPERATOR_NEW_BODY(false); }
COPYPROF_OPERATOR_NEW_ATTR
void *operator new[](uptr size) { COPYPROF_OPERATOR_NEW_BODY(false); }
COPYPROF_OPERATOR_NEW_ATTR
void *operator new(uptr size, std::nothrow_t const &) {
  COPYPROF_OPERATOR_NEW_BODY(true);
}
COPYPROF_OPERATOR_NEW_ATTR
void *operator new[](uptr size, std::nothrow_t const &) {
  COPYPROF_OPERATOR_NEW_BODY(true);
}
COPYPROF_OPERATOR_NEW_ATTR
void *operator new(uptr size, std::align_val_t align) {
  COPYPROF_OPERATOR_NEW_BODY_ALIGN(false);
}
COPYPROF_OPERATOR_NEW_ATTR
void *operator new[](uptr size, std::align_val_t align) {
  COPYPROF_OPERATOR_NEW_BODY_ALIGN(false);
}
COPYPROF_OPERATOR_NEW_ATTR
void *operator new(uptr size, std::align_val_t align, std::nothrow_t const &) {
  COPYPROF_OPERATOR_NEW_BODY_ALIGN(true);
}
COPYPROF_OPERATOR_NEW_ATTR
void *operator new[](uptr size, std::align_val_t align,
                     std::nothrow_t const &) {
  COPYPROF_OPERATOR_NEW_BODY_ALIGN(true);
}
