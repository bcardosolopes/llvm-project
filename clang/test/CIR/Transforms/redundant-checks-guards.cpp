// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies that -cir-libcxx-redundant-checks eliminates redundant element
// access checks proven by:
// 1. Non-zero std::array<T, N> compile-time extent (including parameters).
// 2. Enclosing cir.if guards (!v.empty(), v.size() > 0, v.size() >= K,
//    i < v.size()).
// 3. Preceding early-exit cir.if guards (if (v.empty()) return ...;
//    if (i >= v.size()) return ...;).
// While keeping unproven, mutated, signed-index, goto-bypassed, and
// zero-sized-array accesses checked.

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

template <class T, size_t Nm> struct array {
  T _M_elems[Nm ? Nm : 1];
  constexpr size_t size() const noexcept { return Nm; }
  constexpr bool empty() const noexcept { return Nm == 0; }
  const T &operator[](size_t __n) const noexcept {
    __glibcxx_requires_subscript(__n);
    return _M_elems[__n];
  }
  const T &front() const noexcept {
    __glibcxx_requires_nonempty();
    return _M_elems[0];
  }
  const T &back() const noexcept {
    __glibcxx_requires_nonempty();
    return _M_elems[Nm ? Nm - 1 : 0];
  }
};
} // namespace std

extern "C" void side_effect(std::vector<int> &);
extern "C" size_t mutate_and_get_idx(std::vector<int> &);

// 1. Parameter std::array<int, 4>: front(), back(), a[0], a[3] all proven.
// CHECK-LABEL: cir.func dso_local @_Z13arr_param_posRKSt5arrayIiLm4EE
// CHECK: cir.call @_ZNKSt5arrayIiLm4EEixEm.nochk(
// CHECK: cir.call @_ZNKSt5arrayIiLm4EEixEm.nochk(
// CHECK: cir.call @_ZNKSt5arrayIiLm4EE5frontEv.nochk(
// CHECK: cir.call @_ZNKSt5arrayIiLm4EE4backEv.nochk(
// CHECK: cir.return
int arr_param_pos(const std::array<int, 4> &a) {
  return a[0] + a[3] + a.front() + a.back();
}

// 2. Parameter std::array<int, 4> with OOB constant index 4 stays checked.
// CHECK-LABEL: cir.func dso_local @_Z13arr_param_oobRKSt5arrayIiLm4EE
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt5arrayIiLm4EEixEm(
// CHECK: cir.return
int arr_param_oob(const std::array<int, 4> &a) { return a[4]; }

// 3. Enclosing `if (!v.empty())` proves front(), back(), and v[0].
// CHECK-LABEL: cir.func dso_local @_Z15if_not_empty_okRKSt6vectorIiSaIiEE
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE5frontEv.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE4backEv.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm.nochk(
// CHECK: cir.return
int if_not_empty_ok(const std::vector<int> &v) {
  if (!v.empty())
    return v.front() + v.back() + v[0];
  return 0;
}

// 4. Enclosing `if (v.size() >= 3)` proves v[0], v[2], front(), back(),
//    while v[3] stays checked.
// CHECK-LABEL: cir.func dso_local @_Z14if_size_ge3_okRKSt6vectorIiSaIiEE
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE5frontEv.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE4backEv.nochk(
// CHECK: cir.return
int if_size_ge3_ok(const std::vector<int> &v) {
  if (v.size() >= 3)
    return v[0] + v[2] + v.front() + v.back();
  return 0;
}

// CHECK-LABEL: cir.func dso_local @_Z15if_size_ge3_oobRKSt6vectorIiSaIiEE
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm(
// CHECK: cir.return
int if_size_ge3_oob(const std::vector<int> &v) {
  if (v.size() >= 3)
    return v[3];
  return 0;
}

// 5. Enclosing `if (i < v.size())` proves v[i], v.front(), v.back().
// CHECK-LABEL: cir.func dso_local @_Z11if_lt_sz_okRKSt6vectorIiSaIiEEm
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE5frontEv.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE4backEv.nochk(
// CHECK: cir.return
int if_lt_sz_ok(const std::vector<int> &v, size_t i) {
  if (i < v.size())
    return v[i] + v.front() + v.back();
  return 0;
}

// 6. Early-return guards: `if (v.empty()) return 0;` and `if (i >= v.size())
//    return 0;`.
// CHECK-LABEL: cir.func dso_local @_Z17early_ret_nonemptRKSt6vectorIiSaIiEE
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE5frontEv.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE4backEv.nochk(
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm.nochk(
// CHECK: cir.return
int early_ret_nonempt(const std::vector<int> &v) {
  if (v.empty())
    return 0;
  return v.front() + v.back() + v[0];
}

// CHECK-LABEL: cir.func dso_local @_Z15early_ret_lt_szRKSt6vectorIiSaIiEEm
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm.nochk(
// CHECK: cir.return
int early_ret_lt_sz(const std::vector<int> &v, size_t i) {
  if (i >= v.size())
    return 0;
  return v[i];
}

// 7. NEGATIVE: mutation between guard and access stays checked.
// CHECK-LABEL: cir.func dso_local @_Z15neg_mut_betweenRSt6vectorIiSaIiEE
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE5frontEv(
// CHECK: cir.return
int neg_mut_between(std::vector<int> &v) {
  const std::vector<int> &cv = v;
  if (!cv.empty()) {
    side_effect(v);
    return cv.front();
  }
  return 0;
}

// 8. NEGATIVE: index mutated between guard and access stays checked.
// CHECK-LABEL: cir.func dso_local @_Z15neg_idx_mutatedRKSt6vectorIiSaIiEEm
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm(
// CHECK: cir.return
int neg_idx_mutated(const std::vector<int> &v, size_t i) {
  if (i < v.size()) {
    ++i;
    return v[i];
  }
  return 0;
}

// 9. NEGATIVE: signed comparison `i < (int)v.size()` (i may be -1) stays
//    checked.
// CHECK-LABEL: cir.func dso_local @_Z14neg_signed_cmpRKSt6vectorIiSaIiEEi
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm(
// CHECK: cir.return
int neg_signed_cmp(const std::vector<int> &v, int i) {
  if (i < static_cast<int>(v.size()))
    return v[i];
  return 0;
}

// 10. NEGATIVE: condition evaluates v.size() before mutating call stays
//     checked.
// CHECK-LABEL: cir.func dso_local @_Z15neg_mut_in_condRSt6vectorIiSaIiEE
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE5frontEv(
// CHECK: cir.return
int neg_mut_in_cond(std::vector<int> &v) {
  const std::vector<int> &cv = v;
  if (cv.size() > mutate_and_get_idx(v))
    return cv.front();
  return 0;
}

// 11. NEGATIVE: goto bypasses early-return guard -> function skipped.
// CHECK-LABEL: cir.func dso_local @_Z15neg_goto_bypassRKSt6vectorIiSaIiEEb
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE5frontEv(
// CHECK: cir.return
int neg_goto_bypass(const std::vector<int> &v, bool jump) {
  if (jump)
    goto after;
  if (v.empty())
    return 0;
after:
  return v.front();
}

// 12. NEGATIVE: post-increment in guard condition (`i++ < v.size()`) mutates
//     index before access -> stays checked.
// CHECK-LABEL: cir.func dso_local @_Z14neg_postinc_ifRKSt6vectorIiSaIiEEm
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEEixEm(
// CHECK: cir.return
int neg_postinc_if(const std::vector<int> &v, size_t i) {
  if (i++ < v.size())
    return v[i];
  return 0;
}

// 13. NEGATIVE: pointer rebound to another vector between guard and access ->
//     stays checked.
// CHECK-LABEL: cir.func dso_local @_Z14neg_ptr_rebindRKSt6vectorIiSaIiEES3_
// CHECK-NOT: .nochk
// CHECK: cir.call @_ZNKSt6vectorIiSaIiEE5frontEv(
// CHECK: cir.return
int neg_ptr_rebind(const std::vector<int> &a, const std::vector<int> &b) {
  const std::vector<int> *p = &a;
  if (!p->empty()) {
    p = &b;
    return p->front();
  }
  return 0;
}

// OFF-NOT: .nochk
