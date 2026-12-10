// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-libcxx-redundant-checks -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Regression test for a hardening-check miscompile: `facts.memoryFree` in
// `LibcxxRedundantChecksPass` must only mark read-only `front()`/`back()`/
// `top()` accessors as memory-free, NEVER mutating `pop_back()`/`pop_front()`/
// `pop()` accessors (which also map to `Accessor::Front`/`Accessor::Back`).
// Otherwise a loop `for (i = 0; i < v.size(); ++i) { v.pop_back(); v[i]; }`
// falsely proves `i < v.size()` invariant across `v.pop_back()` and deletes
// the out-of-bounds trap on `v[i]`.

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
#define __glibcxx_requires_nonempty() __glibcxx_assert(!this->empty())

namespace std {
template <class T> struct allocator {};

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
  bool empty() const noexcept {
    return this->_M_impl._M_start == this->_M_impl._M_finish;
  }
  T &operator[](size_t __n) noexcept {
    __glibcxx_requires_subscript(__n);
    return this->_M_impl._M_start[__n];
  }
  T &front() noexcept {
    __glibcxx_requires_nonempty();
    return *this->_M_impl._M_start;
  }
  void pop_back() noexcept {
    __glibcxx_requires_nonempty();
    --this->_M_impl._M_finish;
  }
};
} // namespace std

// 1. Negative (MUST NOT optimize!): `v.pop_back()` shrinks `v` inside the
//    loop, so `v[i]` MUST NOT route to `.nochk`!
// ON-LABEL: cir.func dso_local @_Z16neg_pop_in_loop_RSt6vectorIiSaIiEE
// ON-NOT: ixEm.nochk
// ON: cir.call @_ZNSt6vectorIiSaIiEEixEm(
int neg_pop_in_loop_(std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i) {
    if (i == 0)
      v.pop_back();
    s += v[i];
  }
  return s;
}

// 2. Positive (read-only `v.front()` still memory-free): `v.front()` does NOT
//    change `v.size()`, so both `v.front()` and `v[i]` STILL route to `.nochk`!
// ON-LABEL: cir.func dso_local @_Z17pos_front_in_loopRSt6vectorIiSaIiEE
// ON: cir.call @_ZNSt6vectorIiSaIiEE5frontEv.nochk
// ON: cir.call @_ZNSt6vectorIiSaIiEEixEm.nochk
int pos_front_in_loop(std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i)
    s += v.front() + v[i];
  return s;
}

// OFF-LABEL: cir.func dso_local @_Z17pos_front_in_loopRSt6vectorIiSaIiEE
// OFF-NOT: .nochk
