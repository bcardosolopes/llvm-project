// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=bounds,unroll,census \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-analysis=cir-loop-opt %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LoopContainerAdapter recognizes:
// 1. libc++ `std::__1::basic_string_view` (`string_view` typedef too) for
//    checked `operator[]` bounds elimination (`__data_` at member 0).
// 2. NVIDIA libcu++ `cuda::std::__4::array<T, N>`, `cuda::std::__4::span<T, N>`
//    (counted + range-for via `cuda::std::__4::__wrap_iter`), and dynamic
//    `cuda::std::__4::span<T>` for constant trip folding, unrolling, and
//    checked `operator[]` bounds elimination.
// 3. Negatives: `cuda::std::__4::array<int, 0>` (`trip: 0`), dynamic
//    `cuda::std::__4::span<int>` (no constant trip), and by-reference written
//    `cuda::std::__4::span<int> &` (not hoisted).

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class C, class Traits = char_traits<C>> class basic_string_view {
  const C *__data_;
  size_t __size_;

public:
  constexpr size_t size() const noexcept { return __size_; }
  constexpr const C &operator[](size_t i) const noexcept { return __data_[i]; }
};
using string_view = basic_string_view<char>;
} // namespace __1
} // namespace std

namespace cuda {
namespace std {
inline namespace __4 {
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

template <class Iter> class __wrap_iter {
  Iter __i_;

public:
  constexpr explicit __wrap_iter(Iter i) noexcept : __i_(i) {}
  constexpr auto &operator*() const noexcept { return *__i_; }
  constexpr __wrap_iter &operator++() noexcept {
    ++__i_;
    return *this;
  }
  friend constexpr bool operator!=(const __wrap_iter &a,
                                   const __wrap_iter &b) noexcept {
    return a.__i_ != b.__i_;
  }
};

template <class T, size_t N> struct array {
  T __elems_[N == 0 ? 1 : N];
  constexpr size_t size() const noexcept { return N; }
  constexpr const T &operator[](size_t i) const noexcept { return __elems_[i]; }
};

template <class T, size_t Extent = dynamic_extent> class span {
  T *__data_;

public:
  constexpr size_t size() const noexcept { return Extent; }
  constexpr __wrap_iter<T *> begin() const noexcept {
    return __wrap_iter<T *>(__data_);
  }
  constexpr __wrap_iter<T *> end() const noexcept {
    return __wrap_iter<T *>(__data_ + Extent);
  }
  constexpr T &operator[](size_t i) const noexcept { return __data_[i]; }
};

template <class T> class span<T, dynamic_extent> {
  T *__data_;
  size_t __size_;

public:
  constexpr size_t size() const noexcept { return __size_; }
  constexpr T &operator[](size_t i) const noexcept { return __data_[i]; }
};
} // namespace __4
} // namespace std
} // namespace cuda

// 1. libc++ std::__1::string_view: operator[] replaced via hoisted `__data_`.
// CIR-LABEL: cir.func dso_local @_Z13sum_libcxx_svNSt3__117basic_string_viewIcNS_11char_traitsIcEEEE
// CIR: cir.get_member {{.*}}[0] {name = "__data_"}
// CIR-NOT: _ZNKSt3__117basic_string_viewIcNS_11char_traitsIcEEEixEm(
// CIR: cir.return
int sum_libcxx_sv(std::string_view sv) {
  int s = 0;
  for (size_t i = 0; i < sv.size(); ++i)
    s += static_cast<unsigned char>(sv[i]);
  return s;
}

// 2. cuda::std::array<float, 4>: counted loop gets trip=4 and removes [].
// REMARK-DAG: "func":"_Z14sum_cuda_arrayRKN4cuda3std3__45arrayIfLm4EEE"{{.*}}"trip":4
// CIR-LABEL: cir.func dso_local @_Z14sum_cuda_arrayRKN4cuda3std3__45arrayIfLm4EEE
// CIR-NOT: _ZNK4cuda3std3__45arrayIfLm4EEixEm(
// CIR: cir.return
float sum_cuda_array(const cuda::std::array<float, 4> &a) {
  float s = 0.0f;
  for (size_t i = 0; i < a.size(); ++i)
    s += a[i];
  return s;
}

// 3. cuda::std::span<const float, 4> range-for: wrap-iter raised, trip=4, unrolled.
// REMARK-DAG: "func":"_Z19sum_cuda_span_rangeN4cuda3std3__44spanIKfLm4EEE"{{.*}}"trip":4
// CIR-LABEL: cir.func dso_local @_Z19sum_cuda_span_rangeN4cuda3std3__44spanIKfLm4EEE
// CIR-NOT: cir.for
// CIR: cir.return
float sum_cuda_span_range(cuda::std::span<const float, 4> sp) {
  float s = 0.0f;
  for (float x : sp)
    s += x;
  return s;
}

// 4. Dynamic cuda::std::span<const float>: operator[] hoisted via `__data_`.
// CIR-LABEL: cir.func dso_local @_Z17sum_cuda_span_dynN4cuda3std3__44spanIKfLm18446744073709551615EEE
// CIR: cir.get_member {{.*}}[0] {name = "__data_"}
// CIR-NOT: _ZNK4cuda3std3__44spanIKfLm18446744073709551615EEixEm(
// CIR: cir.return
float sum_cuda_span_dyn(cuda::std::span<const float> sp) {
  float s = 0.0f;
  for (size_t i = 0; i < sp.size(); ++i)
    s += sp[i];
  return s;
}

// 5. NEGATIVE: cuda::std::array<int, 0> has trip=0 (not 1).
// REMARK-DAG: "func":"_Z19neg_cuda_zero_arrayRKN4cuda3std3__45arrayIiLm0EEE"{{.*}}"trip":0
int neg_cuda_zero_array(const cuda::std::array<int, 0> &a) {
  int s = 0;
  for (size_t i = 0; i < a.size(); ++i)
    s += a[i];
  return s;
}

// 6. NEGATIVE: by-reference written cuda::std::span<int> & MUST NOT hoist [].
// CIR-LABEL: cir.func dso_local @_Z21neg_cuda_aliased_spanRN4cuda3std3__44spanIiLm18446744073709551615EEE
// CIR: _ZNK4cuda3std3__44spanIiLm18446744073709551615EEixEm(
// CIR: cir.return
void neg_cuda_aliased_span(cuda::std::span<int> &sp) {
  for (size_t i = 0; i < sp.size(); ++i)
    sp[i] = static_cast<int>(i);
}

// OFF-LABEL: cir.func dso_local @_Z13sum_libcxx_svNSt3__117basic_string_viewIcNS_11char_traitsIcEEEE
// OFF: _ZNKSt3__117basic_string_viewIcNS_11char_traitsIcEEEixEm(
