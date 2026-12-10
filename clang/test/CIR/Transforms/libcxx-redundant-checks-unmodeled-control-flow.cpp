// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 \
// RUN:   -fexceptions -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir

// cir-libcxx-redundant-checks takes no fact from, and makes no rewrite in, a
// function whose control flow the regions do not describe: there a case label
// sits inside the compound statement of an earlier case, as in Duff's device,
// and the switch enters that case past the ops before it, so block order is
// not execution order. The guarded v[i] of nested() keeps its check; the same
// code with a flat switch loses it.

using size_t = __SIZE_TYPE__;

using size_t = __SIZE_TYPE__;

namespace std {
[[noreturn]] void __replacement_assert(const char *, int, const char *,
                                       const char *);
} // namespace std

#define __glibcxx_assert_impl(_Condition)                                      \
  if (__builtin_expect(!bool(_Condition), false)) {                            \
    std::__replacement_assert(__FILE__, __LINE__, __PRETTY_FUNCTION__,         \
                              #_Condition);                                    \
  }
#define __glibcxx_assert(cond)                                                 \
  do {                                                                         \
    __glibcxx_assert_impl(cond);                                               \
  } while (false)
#define __glibcxx_requires_subscript(_N) __glibcxx_assert(_N < this->size())
#define __glibcxx_requires_nonempty() __glibcxx_assert(!this->empty())

namespace std {
template <class T> struct allocator {};
template <class T, class Alloc> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start;
    T *_M_finish;
    T *_M_end_of_storage;
  } _M_impl;
};

template <class T, class Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
  using _Vector_base<T, Alloc>::_M_impl;

public:
  size_t size() const noexcept { return _M_impl._M_finish - _M_impl._M_start; }
  bool empty() const noexcept { return _M_impl._M_start == _M_impl._M_finish; }
  void clear() noexcept { _M_impl._M_finish = _M_impl._M_start; }
  const T &operator[](size_t __n) const noexcept {
    __glibcxx_requires_subscript(__n);
    return *(_M_impl._M_start + __n);
  }
  const T &front() const noexcept {
    __glibcxx_requires_nonempty();
    return *_M_impl._M_start;
  }
  const T &back() const noexcept {
    __glibcxx_requires_nonempty();
    return *(_M_impl._M_finish - 1);
  }
};
} // namespace std

// CHECK-LABEL: cir.func dso_local @_Z6nestedRKSt6vectorIiSaIiEEmi(
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm(
// CHECK-NOT: .nochk
// CHECK: cir.return
int nested(const std::vector<int> &v, size_t i, int k) {
  int r = 0;
  if (i < v.size())
    r = v[i];
  switch (k) {
  case 0: {
    r += 1;
  case 1:
    r += 2;
  }
  }
  return r;
}

// CHECK-LABEL: cir.func dso_local @_Z4flatRKSt6vectorIiSaIiEEmi(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm.nochk(
// CHECK: cir.return
int flat(const std::vector<int> &v, size_t i, int k) {
  int r = 0;
  if (i < v.size())
    r = v[i];
  switch (k) {
  case 0:
    r += 1;
    [[fallthrough]];
  case 1:
    r += 2;
  }
  return r;
}

// The switch enters the case for 1 past the early return that guards v[i]:
// the check stays.
// CHECK-LABEL: cir.func dso_local @_Z6bypassRKSt6vectorIiSaIiEEmi(
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm(
// CHECK-NOT: .nochk
// CHECK: cir.return
int bypass(const std::vector<int> &v, size_t i, int k) {
  switch (k) {
  case 0: {
    if (i >= v.size())
      return 0;
  case 1:
    return v[i];
  }
  }
  return 0;
}
