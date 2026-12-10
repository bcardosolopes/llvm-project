// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -target-cpu haswell \
// RUN:   -O2 -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=bounds %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -target-cpu haswell \
// RUN:   -O2 -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LoopAnalysis treats x86 pure register intrinsics (CRC32, BMI2),
// `__builtin_prefetch`, and `__builtin_assume` as memory-free and
// non-escaping, unlocking `transformBounds` data-pointer hoisting and
// `operator[]` elimination on `std::vector`, while keeping `__builtin_ia32_rdtsc`
// conservatively unknown.

using size_t = __SIZE_TYPE__;
using uint64_t = unsigned long long;

namespace std {
inline namespace __1 {
template <class T> struct allocator {};
template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_;
  T *__end_;
  T *__cap_;

public:
  size_t size() const noexcept { return static_cast<size_t>(__end_ - __begin_); }
  const T &operator[](size_t i) const noexcept { return __begin_[i]; }
};
} // namespace __1
} // namespace std

// Positive: prefetch + assume + crc32 + bzhi -> hoists __begin_ & replaces []!
// CIR-LABEL: cir.func dso_local @_Z23pos_prefetch_assume_crcRKNSt3__16vectorIyNS_9allocatorIyEEEEb
// CIR: cir.get_member
// CIR: cir.for
// CIR: cir.ptr_stride
// CIR: cir.prefetch
// CIR: cir.assume
// CIR-NOT: vectorIyNS_9allocatorIyEEEixEm(
// CIR: cir.return
uint64_t pos_prefetch_assume_crc(const std::vector<uint64_t> &v, bool ok) {
  uint64_t acc = 0;
  for (size_t i = 0; i < v.size(); ++i) {
    __builtin_prefetch(&v[i], 0, 3);
    __builtin_assume(ok);
    uint64_t masked = __builtin_ia32_bzhi_di(v[i], 32);
    acc = __builtin_ia32_crc32di(acc, masked);
  }
  return acc;
}

// NEGATIVE: rdtsc MUST stay unknown -> keeps operator[] unhoisted!
// CIR-LABEL: cir.func dso_local @_Z9neg_rdtscRKNSt3__16vectorIyNS_9allocatorIyEEEE
// CIR: cir.for
// CIR: cir.call @_ZNKSt3__16vectorIyNS_9allocatorIyEEEixEm(
// CIR: cir.return
uint64_t neg_rdtsc(const std::vector<uint64_t> &v) {
  uint64_t acc = 0;
  for (size_t i = 0; i < v.size(); ++i)
    acc += v[i] + __builtin_ia32_rdtsc();
  return acc;
}

// OFF-LABEL: cir.func dso_local @_Z23pos_prefetch_assume_crc
// OFF: cir.for
// OFF: cir.call @_ZNKSt3__16vectorIyNS_9allocatorIyEEEixEm(
