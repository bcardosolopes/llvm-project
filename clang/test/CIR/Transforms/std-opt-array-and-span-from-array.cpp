// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt.cpp` folds `size()`, `empty()`, and `max_size()`
// on audited `std::array<T, N>` (including `N == 0`) for any receiver, and
// folds `std::span` observers constructed from `std::array<T, N>` (including
// chained `subspan`), while rejecting explicit specializations, user-namespace
// `array`, and escaped/reassigned spans.

namespace std {
using size_t = __SIZE_TYPE__;
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

template <class T, size_t N> struct array {
  T _M_elems[N == 0 ? 1 : N];
  constexpr size_t size() const noexcept;
  constexpr size_t max_size() const noexcept;
  constexpr bool empty() const noexcept;
};

struct CustomTag {};
template <> struct array<CustomTag, 8> {
  int _M_elems[8];
  constexpr size_t size() const noexcept;
  constexpr bool empty() const noexcept;
};

template <class T, size_t Extent = dynamic_extent> class span {
  T *_M_ptr;
  size_t _M_extent;

public:
  constexpr span() noexcept;
  template <class U, size_t N> constexpr span(array<U, N> &a) noexcept;
  template <class U, size_t N> constexpr span(const array<U, N> &a) noexcept;
  constexpr span &operator=(const span &) noexcept;
  ~span() noexcept;
  constexpr size_t size() const noexcept;
  constexpr size_t size_bytes() const noexcept;
  constexpr bool empty() const noexcept;
  constexpr span<T, dynamic_extent>
  subspan(size_t offset, size_t count = dynamic_extent) const noexcept;
};
} // namespace std

namespace mylib {
template <class T, std::size_t N> struct array {
  T data[N];
  std::size_t size() const noexcept;
};
} // namespace mylib

// 1. Positive: `std::array<int, 16>` parameter `size()`, `max_size()`, `empty()`.
// ON-LABEL: cir.func dso_local @_Z16array_param_foldRKSt5arrayIiLm16EE
// ON-NOT: 4sizeEv
// ON-NOT: 8max_sizeEv
// ON-NOT: 5emptyEv
// ON-DAG: cir.const #cir.int<16>
std::size_t array_param_fold(const std::array<int, 16> &a) {
  return a.size() + a.max_size() + (a.empty() ? 1 : 0);
}

// 2. Positive: `std::array<double, 0>` zero-extent `size()`, `max_size()`,
//    `empty()`.
// ON-LABEL: cir.func dso_local @_Z15array_zero_foldRKSt5arrayIdLm0EE
// ON-NOT: 4sizeEv
// ON-NOT: 8max_sizeEv
// ON-NOT: 5emptyEv
// ON-DAG: cir.const #cir.int<0>
std::size_t array_zero_fold(const std::array<double, 0> &a) {
  return a.size() + a.max_size() + (a.empty() ? 7 : 0);
}

// 3. Positive: local `std::span<const int>` constructed from `std::array<int, 12>`
//    and sliced via `subspan(2, 5)`.
// ON-LABEL: cir.func dso_local @_Z15span_from_arrayRKSt5arrayIiLm12EE
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: 10size_bytesEv
// ON-DAG: cir.const #cir.int<12>
// ON-DAG: cir.const #cir.int<48>
// ON-DAG: cir.const #cir.int<20>
std::size_t span_from_array(const std::array<int, 12> &a) {
  std::span<const int> s(a);
  auto mid = s.subspan(2, 5);
  return s.size() + s.size_bytes() + mid.size_bytes() + (s.empty() ? 1 : 0);
}

// 4. Negative: explicit specialization `std::array<CustomTag, 8>` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z17neg_explicit_specRKSt5arrayISt9CustomTagLm8EE
// ON: 4sizeEv
std::size_t neg_explicit_spec(const std::array<std::CustomTag, 8> &a) {
  return a.size();
}

// 5. Negative: user-namespace `mylib::array<int, 8>` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z14neg_user_arrayRKN5mylib5arrayIiLm8EEE
// ON: 4sizeEv
std::size_t neg_user_array(const mylib::array<int, 8> &a) { return a.size(); }

// 6. Negative: escaped `std::span` built from `std::array` MUST NOT fold!
void escape_span(std::span<const int> *);
// ON-LABEL: cir.func dso_local @_Z16neg_escaped_spanRKSt5arrayIiLm12EE
// ON: 4sizeEv
std::size_t neg_escaped_span(const std::array<int, 12> &a) {
  std::span<const int> s(a);
  escape_span(&s);
  return s.size();
}

// OFF-LABEL: cir.func dso_local @_Z16array_param_foldRKSt5arrayIiLm16EE
// OFF: 4sizeEv
// OFF: 8max_sizeEv
// OFF: 5emptyEv
