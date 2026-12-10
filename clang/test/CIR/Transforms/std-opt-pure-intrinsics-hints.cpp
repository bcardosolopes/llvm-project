// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -target-cpu haswell \
// RUN:   -O2 -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -target-cpu haswell \
// RUN:   -O2 -fclangir -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies StdQueries (`isWriteFreeFunction`, `isReadOnlyNoCaptureOperand`),
// StdContainerOpt (`writesNoOutsideObject`), and ContainerStateAnalysis model
// pure register-only LLVM intrinsics (`x86.sse42.crc32.*`, `x86.bmi.bzhi.*`),
// `cir.prefetch`, `cir.assume`, and `cir.expect` as write-free and
// non-escaping, while keeping `x86.rdtsc` conservatively unknown.

using size_t = __SIZE_TYPE__;
using uint64_t = unsigned long long;

namespace std {
template <class T> struct allocator {};

template <class T, class Alloc = allocator<T>> struct _Vector_base {
  struct _Vector_impl_data {
    T *_M_start = nullptr;
    T *_M_finish = nullptr;
    T *_M_end_of_storage = nullptr;
  } _M_impl;
};

template <class T, class Alloc = allocator<T>>
class vector : _Vector_base<T, Alloc> {
  using Base = _Vector_base<T, Alloc>;
  using Base::_M_impl;
  __attribute__((noinline)) void _M_realloc_insert(T *pos, const T &x);

public:
  vector() noexcept = default;
  ~vector() noexcept {}
  size_t size() const noexcept {
    return static_cast<size_t>(_M_impl._M_finish - _M_impl._M_start);
  }
  void reserve(size_t n);
  void clear() noexcept { _M_impl._M_finish = _M_impl._M_start; }
  const T &operator[](size_t i) const noexcept { return _M_impl._M_start[i]; }
  void push_back(const T &x) {
    if (_M_impl._M_finish != _M_impl._M_end_of_storage) {
      *_M_impl._M_finish = x;
      ++_M_impl._M_finish;
    } else {
      _M_realloc_insert(_M_impl._M_finish, x);
    }
  }
};
} // namespace std

static uint64_t hash_word(const uint64_t *p, uint64_t acc, bool ok) {
  __builtin_prefetch(p, 0, 3);
  __builtin_assume(ok);
  uint64_t masked = __builtin_ia32_bzhi_di(*p, 32);
  return __builtin_ia32_crc32di(acc, masked);
}

// 1. Positive: loop calling prefetch + assume + bzhi + crc32 directly ->
//    `push_back` specialized to `.spec.` (no growth path)!
// CIR-LABEL: cir.func dso_local @_Z20pos_loop_intr_directRSt6vectorIySaIyEERKS1_b
// CIR: cir.call @_ZNSt6vectorIySaIyEE9push_backERKy.spec.
// CIR: cir.return
void pos_loop_intr_direct(std::vector<uint64_t> &out,
                          const std::vector<uint64_t> &src, bool ok) {
  size_t n = src.size();
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    __builtin_prefetch(&src[i], 0, 3);
    __builtin_assume(ok);
    uint64_t m = __builtin_ia32_bzhi_di(src[i], 24);
    uint64_t h = __builtin_ia32_crc32di(i, m);
    out.push_back(h);
  }
}

// 2. Positive: loop calling a helper containing prefetch + assume + bzhi +
//    crc32 -> helper proven write-free -> `push_back` specialized!
// CIR-LABEL: cir.func dso_local @_Z20pos_loop_intr_helperRSt6vectorIySaIyEERKS1_b
// CIR: cir.call @_ZNSt6vectorIySaIyEE9push_backERKy.spec.
// CIR: cir.return
void pos_loop_intr_helper(std::vector<uint64_t> &out,
                          const std::vector<uint64_t> &src, bool ok) {
  size_t n = src.size();
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    uint64_t h = hash_word(&src[i], i, ok);
    out.push_back(h);
  }
}

// 3. NEGATIVE: `__builtin_ia32_rdtsc` MUST stay conservative -> no `.spec.`!
// CIR-LABEL: cir.func dso_local @_Z14neg_loop_rdtscRSt6vectorIySaIyEERKS1_
// CIR-NOT: push_backERKy.spec.
// CIR: cir.call @_ZNSt6vectorIySaIyEE9push_backERKy(
// CIR: cir.return
void neg_loop_rdtsc(std::vector<uint64_t> &out,
                    const std::vector<uint64_t> &src) {
  size_t n = src.size();
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    uint64_t t = __builtin_ia32_rdtsc();
    out.push_back(src[i] ^ t);
  }
}

// OFF-LABEL: cir.func dso_local @_Z20pos_loop_intr_direct
// OFF-NOT: .spec.
// OFF: cir.call @_ZNSt6vectorIySaIyEE9push_backERKy(
