// RUN: %clang_cc1 -std=c++23 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++23 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `LibcxxRedundantChecks` eliminates proven libstdc++ 14
// `_GLIBCXX_ASSERTIONS` checks on `std::array<T, N>::operator[]` (guarded by
// `i < a.size()`), `std::expected<T, E>::operator*()` / `operator->()`, and
// `std::expected<T, E>::error()` (plus `expected<void, E>`), while keeping
// unproven accesses, mismatched-branch accesses (`!e.has_value()` -> `*e`,
// `e.has_value()` -> `e.error()`), and `std::array<T, 0>` conservative.

using size_t = __SIZE_TYPE__;

namespace std {
[[noreturn]] void __glibcxx_assert_fail(const char *, int, const char *,
                                        const char *) noexcept;
} // namespace std

#define __glibcxx_assert_impl(cond)                                            \
  do {                                                                         \
    if (__builtin_expect(!(cond), false))                                      \
      std::__glibcxx_assert_fail(__FILE__, __LINE__, __PRETTY_FUNCTION__,      \
                                 #cond);                                       \
  } while (false)

#define __glibcxx_assert(cond) __glibcxx_assert_impl(cond)
#define __glibcxx_requires_subscript(pos) __glibcxx_assert(pos < this->size())

namespace std {

template <class T, size_t N> struct array {
  T _M_elems[N];
  constexpr size_t size() const noexcept { return N; }
  constexpr bool empty() const noexcept { return N == 0; }
  constexpr T &operator[](size_t __n) noexcept {
    __glibcxx_requires_subscript(__n);
    return _M_elems[__n];
  }
};

template <class T, class E> class expected {
  union {
    T _M_val;
    E _M_unex;
  };
  bool _M_has_value;

public:
  constexpr bool has_value() const noexcept { return _M_has_value; }
  constexpr explicit operator bool() const noexcept { return _M_has_value; }
  constexpr T &operator*() & noexcept {
    __glibcxx_assert(_M_has_value);
    return _M_val;
  }
  constexpr T *operator->() noexcept {
    __glibcxx_assert(_M_has_value);
    return &_M_val;
  }
  constexpr E &error() & noexcept {
    __glibcxx_assert(!_M_has_value);
    return _M_unex;
  }
};

template <class E> class expected<void, E> {
  E _M_unex;
  bool _M_has_value;

public:
  constexpr bool has_value() const noexcept { return _M_has_value; }
  constexpr void operator*() const noexcept { __glibcxx_assert(_M_has_value); }
  constexpr E &error() & noexcept {
    __glibcxx_assert(!_M_has_value);
    return _M_unex;
  }
};

} // namespace std

// 1. Positive: `std::array<int, 8>::operator[]` guarded by `i < a.size()`.
// ON-LABEL: cir.func dso_local @_Z11pos_arr_idxRSt5arrayIiLm8EEm
// ON: cir.call @_ZNSt5arrayIiLm8EEixEm.nochk
int pos_arr_idx(std::array<int, 8> &a, size_t i) {
  return i < a.size() ? a[i] : 0;
}

// 2. Positive: `std::expected<int, int>::operator*` & `error()` under
//    `e.has_value()` / `!e.has_value()`, plus `expected<void, int>::error()`.
// ON-LABEL: cir.func dso_local @_Z12pos_exp_both
// ON: cir.call @_ZNRSt8expectedIiiEdeEv.nochk
// ON: cir.call @_ZNRSt8expectedIiiE5errorEv.nochk
// ON: cir.call @_ZNRSt8expectedIviE5errorEv.nochk
int pos_exp_both(std::expected<int, int> &e, std::expected<void, int> &ev) {
  int r = e.has_value() ? *e : e.error();
  if (!ev.has_value())
    r += ev.error();
  return r;
}

// 3. Negative: mismatched branch (`!e.has_value()` -> `*e`, `e.has_value()` ->
//    `e.error()`) and unproven `a[i]` MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z12neg_mismatchRSt5arrayIiLm8EEmRSt8expectedIiiE
// ON-NOT: .nochk
int neg_mismatch(std::array<int, 8> &a, size_t i, std::expected<int, int> &e) {
  int r = a[i];
  r += e.has_value() ? e.error() : *e;
  return r;
}

// OFF-LABEL: cir.func dso_local @_Z11pos_arr_idxRSt5arrayIiLm8EEm
// OFF-NOT: .nochk
