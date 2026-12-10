// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt.cpp` folds `size()`, `empty()`, and `size_bytes()`
// on static-extent `std::span<T, N>` (including runtime parameters and zero
// extent) and locally initialized dynamic-extent `std::span<T>` (default ctor,
// pointer+length, C array, static-extent conversion), while refusing mutated,
// escaped, runtime-count, and `size_bytes()`-overflowing spans.

namespace std {
using size_t = __SIZE_TYPE__;
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

template <class T, size_t Extent = dynamic_extent>
class span {
  T *_M_ptr;
  size_t _M_extent;

public:
  constexpr span() noexcept;
  constexpr span(T *first, size_t count) noexcept;
  template <size_t N>
  constexpr span(T (&arr)[N]) noexcept;
  template <class U, size_t OtherExtent>
  constexpr span(const span<U, OtherExtent> &other) noexcept;
  constexpr span(const span &) noexcept = default;
  constexpr span &operator=(const span &) noexcept;
  ~span() noexcept;
  constexpr size_t size() const noexcept;
  constexpr size_t size_bytes() const noexcept;
  constexpr bool empty() const noexcept;
};
} // namespace std

void escape_span(std::span<int> *);

// 1. Positive: static-extent parameter `span<const double, 8>` folds size (8),
//    empty (false), and size_bytes (64).
// ON-LABEL: cir.func dso_local @_Z18static_extent_foldSt4spanIKdLm8EE
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: 10size_bytesEv
// ON-DAG: cir.const #cir.int<8>
// ON-DAG: cir.const #cir.int<64>
std::size_t static_extent_fold(std::span<const double, 8> s) {
  return s.size() + s.size_bytes() + (s.empty() ? 100 : 0);
}

// 1b. Positive: direct `empty()` folds to `#false` / `#true`.
// ON-LABEL: cir.func dso_local @_Z15static_nonemptySt4spanIiLm4EE
// ON-NOT: 5emptyEv
// ON: cir.const #false
bool static_nonempty(std::span<int, 4> s) { return s.empty(); }

// 2. Positive: zero static-extent `span<int, 0>` folds empty (true), size (0),
//    and size_bytes (0).
// ON-LABEL: cir.func dso_local @_Z16zero_extent_foldSt4spanIiLm0EE
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: 10size_bytesEv
// ON: cir.const #cir.int<0>
std::size_t zero_extent_fold(std::span<int, 0> s) {
  return s.size() + s.size_bytes();
}

// ON-LABEL: cir.func dso_local @_Z17zero_extent_emptySt4spanIiLm0EE
// ON-NOT: 5emptyEv
// ON: cir.const #true
bool zero_extent_empty(std::span<int, 0> s) { return s.empty(); }

// 3. Positive: dynamic-extent local span from default ctor, ptr+len, C array,
//    and static-extent span conversion.
// ON-LABEL: cir.func dso_local @_Z18dynamic_local_foldPi
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: 10size_bytesEv
// ON: cir.const #cir.int<96>
std::size_t dynamic_local_fold(int *p) {
  std::span<int> empty_s;
  std::span<int> ptr_s(p, 6);
  int arr[12] = {};
  std::span<int> arr_s(arr);
  std::span<int, 5> fixed_s(p, 5);
  std::span<int> conv_s(fixed_s);
  return (empty_s.empty() ? 1 : 0) + ptr_s.size() + ptr_s.size_bytes() +
         arr_s.size() + arr_s.size_bytes() + conv_s.size();
}

// 4. Negative: dynamic-extent span reassigned via copy-assignment MUST NOT fold.
// ON-LABEL: cir.func dso_local @_Z18neg_reassigned_lenPiSt4spanIiLm18446744073709551615EE
// ON: 4sizeEv
std::size_t neg_reassigned_len(int *p, std::span<int> other) {
  std::span<int> s(p, 6);
  s = other;
  return s.size();
}

// 5. Negative: dynamic-extent span escaped by pointer MUST NOT fold.
// ON-LABEL: cir.func dso_local @_Z15neg_escaped_lenPi
// ON: 4sizeEv
std::size_t neg_escaped_len(int *p) {
  std::span<int> s(p, 6);
  escape_span(&s);
  return s.size();
}

// 6. Negative: dynamic-extent runtime-count span MUST NOT fold.
// ON-LABEL: cir.func dso_local @_Z15neg_runtime_lenPim
// ON: 4sizeEv
std::size_t neg_runtime_len(int *p, std::size_t n) {
  std::span<int> s(p, n);
  return s.size();
}

// 7. Negative: `size_bytes()` overflow on `double` (`n * 8 > UINT64_MAX`) MUST
//    NOT fold `size_bytes()` (even though `size()` itself fits).
// ON-LABEL: cir.func dso_local @_Z23neg_size_bytes_overflowPd
// ON: 10size_bytesEv
std::size_t neg_size_bytes_overflow(double *p) {
  std::span<double> s(p, 0x4000000000000000ULL);
  return s.size_bytes();
}

// OFF-LABEL: cir.func dso_local @_Z18static_extent_foldSt4spanIKdLm8EE
// OFF: 4sizeEv
// OFF: 10size_bytesEv
// OFF: 5emptyEv
