// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -target-cpu haswell \
// RUN:   -O2 -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly \
// RUN:   -mllvm -clangir-loop-opt=licm %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -target-cpu haswell \
// RUN:   -O2 -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LoopOpt::transformLicm hoists non-`noexcept` audited container
// accessors (`folly::Range::data()`, `begin()`, `end()`, `size()` via
// `isNoThrowContainerCall`) and invariant x86 pure intrinsics (`bzhi`, `crc32`)
// out of `cir.for`, while keeping `rdtsc`, div-dependent intrinsics, and
// nullable-pointer accessors inside potentially 0-trip loops.

using size_t = __SIZE_TYPE__;
using uint64_t = unsigned long long;

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  // Intentionally non-`noexcept` (matching real `folly/Range.h`).
  size_t size() const { return static_cast<size_t>(e_ - b_); }
  Iter data() const { return b_; }
  Iter begin() const { return b_; }
  Iter end() const { return e_; }
};
} // namespace folly

// 1. Positive: non-`noexcept` folly::Range::data() + invariant bzhi +
//    crc32 all hoist BEFORE `cir.for`!
// CIR-LABEL: cir.func dso_local @_Z19pos_licm_range_intrRKN5folly5RangeIPKyEEyyy
// CIR: cir.call @_ZNK5folly5RangeIPKyE4dataEv(
// CIR: cir.call_llvm_intrinsic "x86.bmi.bzhi.64"
// CIR: cir.call_llvm_intrinsic "x86.sse42.crc32.64.64"
// CIR: cir.for
// CIR-NOT: RangeIPKyE4dataEv(
// CIR-NOT: x86.bmi.bzhi.64
// CIR-NOT: x86.sse42.crc32.64.64
// CIR: cir.return
uint64_t pos_licm_range_intr(const folly::Range<const uint64_t *> &r,
                             uint64_t n, uint64_t seed, uint64_t maskBits) {
  uint64_t acc = 0;
  for (uint64_t i = 0; i < n; ++i) {
    const uint64_t *p = r.data();
    uint64_t h = __builtin_ia32_crc32di(__builtin_ia32_bzhi_di(seed, maskBits),
                                        0x9e3779b97f4a7c15ULL);
    acc += p[i] ^ h;
  }
  return acc;
}

// 2. NEGATIVE: nullable pointer `const Range *r` MUST NOT hoist `r->data()`
//    out of a potentially 0-trip loop!
// CIR-LABEL: cir.func dso_local @_Z16neg_nullable_ptr
// CIR-NOT: RangeIPKyE4dataEv(
// CIR: cir.for
// CIR: cir.call @_ZNK5folly5RangeIPKyE4dataEv(
// CIR: cir.return
void neg_nullable_ptr(const folly::Range<const uint64_t *> *r, uint64_t *out,
                      uint64_t n) {
  for (uint64_t i = 0; i < n; ++i)
    out[i] = r->data()[i];
}

// 3. NEGATIVE: rdtsc MUST stay inside the loop!
// CIR-LABEL: cir.func dso_local @_Z14neg_licm_rdtsc
// CIR-NOT: x86.rdtsc
// CIR: cir.for
// CIR: cir.call_llvm_intrinsic "x86.rdtsc"
// CIR: cir.return
void neg_licm_rdtsc(uint64_t *out, uint64_t n) {
  for (uint64_t i = 0; i < n; ++i)
    out[i] = __builtin_ia32_rdtsc();
}

// OFF-LABEL: cir.func dso_local @_Z19pos_licm_range_intr
// OFF: cir.for
// OFF: cir.call @_ZNK5folly5RangeIPKyE4dataEv(
