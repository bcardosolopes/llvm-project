// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -clangir-loop-opt=all -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies two `LoopContainerAdapter.cpp` fixes:
// 1. `getContainerFamily` falls through to `classifyStdRecord` when
//    `!libcxxNamesApply(rec)` instead of returning `std::nullopt` early, so
//    audited `libstdc++` containers (`std::vector`, `std::array`, `std::span`,
//    `std::string_view`) are recognized by `LoopAnalysis` and `LoopOpt`.
// 2. `getStdBitsetSizeExtent` recognizes `std::array<T, N>::size()` (and
//    `cuda::std::array<T, N>::size()`) as compile-time constant `N` (deleting
//    zero-extent `array<T, 0>::size()` loops and exposing constant trip counts
//    for `for (i = 0; i < a.size(); ++i)`).

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};

template <class T, size_t N> struct array {
  T _M_elems[N];
  constexpr size_t size() const noexcept { return N; }
};

template <class T> struct array<T, 0> {
  constexpr size_t size() const noexcept { return 0; }
};

template <class T, class Alloc> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start, *_M_finish, *_M_end_of_storage;
  } _M_impl;
};

template <class T, class Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
public:
  size_t size() const noexcept {
    return static_cast<size_t>(this->_M_impl._M_finish -
                               this->_M_impl._M_start);
  }
  const T &operator[](size_t i) const noexcept {
    return this->_M_impl._M_start[i];
  }
};
} // namespace std

// 1. Zero-extent `std::array<int, 0>::size()` loop deleted under `=all`!
// ON-LABEL: cir.func dso_local @_Z16pos_arr0_sz_loopRKSt5arrayIiLm0EE
// ON-NOT: cir.for
// ON: cir.return
int pos_arr0_sz_loop(const std::array<int, 0> &a) {
  int s = 0;
  for (size_t i = 0; i < a.size(); ++i)
    s += 1;
  return s;
}

// 2. Audited `libstdc++` `std::vector<int>` loop with `v.size()` + `v[i]`
//    recognizes `v` via `classifyStdRecord` fallthrough and hoists `v.size()`!
// ON-LABEL: cir.func dso_local @_Z18pos_glibcxx_vec_lpRKSt6vectorIiSaIiEE
// ON: cir.call @_ZNKSt6vectorIiSaIiEE4sizeEv
// ON: cir.for : cond {
// ON-NOT: cir.call @_ZNKSt6vectorIiSaIiEE4sizeEv
// ON: cir.return
int pos_glibcxx_vec_lp(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i)
    s += v[i];
  return s;
}

// OFF-LABEL: cir.func dso_local @_Z16pos_arr0_sz_loopRKSt5arrayIiLm0EE
// OFF: cir.for
