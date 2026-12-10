// RUN: split-file --leading-lines %s %t
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1 -I %t %t/dyn.cpp -o - \
// RUN:   | FileCheck %s --check-prefix=DYN
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1 -I %t %t/const.cpp -o - \
// RUN:   | FileCheck %s --check-prefix=CONST
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1 -emit-cir -I %t \
// RUN:   %t/fbs-dyn.cpp -o - | FileCheck %s --check-prefix=FBDYN
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1 -emit-cir -I %t \
// RUN:   %t/fbs-const.cpp -o - | FileCheck %s --check-prefix=FBCONST

// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1 -I %t %t/lc-dyn.cpp -o - \
// RUN:   | FileCheck %s --check-prefix=LCDYN
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1 -I %t %t/lc-const.cpp -o - \
// RUN:   | FileCheck %s --check-prefix=LCCONST
// The shape checks of cir-libcxx-redundant-checks take a `cir.get_global` in
// the failure path of a check as free only when it has no memory effects. A
// marked access (`tls_init`) that the structured inliner copied there from a
// thread_local's wrapper stands for the initializer, so the check stays. The
// check could never fail, so removing it was not wrong: the test shows that
// these lists ask the op, as every other list does. A thread_local with a
// constant initializer runs nothing, and its twin loses the check. The pairs
// check a libstdc++ assertion, the bounds check of an fbstring method
// (`enforce`) and a libc++ assertion that calls `__libcpp_verbose_abort`.

//--- guards.h
using size_t = __SIZE_TYPE__;

namespace std {
[[noreturn]] void __replacement_assert(const char *, int, const char *,
                                       const char *);
} // namespace std

#define __glibcxx_assert_impl(_Condition)                                      \
  if (__builtin_expect(!bool(_Condition), false)) {                            \
    (void)probe;                                                               \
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

std::vector<int> gv;

// DYN-LABEL: cir.func dso_local @_Z13front_guardedv
// DYN-NOT:     .nochk
// DYN:         cir.call @_ZNKSt6vectorIiSaIiEE5frontEv(
// DYN:         cir.return
// CONST-LABEL: cir.func dso_local @_Z13front_guardedv
// CONST:         cir.call @_ZNKSt6vectorIiSaIiEE5frontEv.nochk(
// CONST:         cir.return
int front_guarded() {
  if (!gv.empty())
    return gv.front();
  return 0;
}

//--- dyn.cpp
struct Probe {
  Probe();
};
thread_local Probe probe;
#include "guards.h"

//--- const.cpp
thread_local int probe = 3;
#include "guards.h"

//--- fbs.h
namespace std {
using size_t = __SIZE_TYPE__;
struct out_of_range {
  explicit out_of_range(const char *);
};
template <class T> struct char_traits {};
template <class T> struct allocator {};
} // namespace std

namespace folly {
template <class Ex, class... Args>
[[noreturn]] void throw_exception(Args &&...args);

template <class CharT> struct fbstring_core {
  const CharT *p_;
  std::size_t sz_;
  std::size_t size() const noexcept { return sz_; }
  const CharT *data() const noexcept { return p_; }
};

template <class E, class T = std::char_traits<E>,
          class A = std::allocator<E>, class Storage = fbstring_core<E>>
class basic_fbstring {
  Storage store_;

  template <class Ex, class... Args>
  __attribute__((noinline)) static void enforce(bool condition,
                                                Args &&...args) {
    if (!condition) {
      (void)probe;
      folly::throw_exception<Ex>(args...);
    }
  }

public:
  using size_type = std::size_t;
  using value_type = E;

  basic_fbstring() noexcept : store_{nullptr, 0} {}
  basic_fbstring(const E *p, size_type n) : store_{p, n} {}
  size_type size() const noexcept { return store_.size(); }
  const E *data() const noexcept { return store_.data(); }

  __attribute__((noinline)) basic_fbstring substr(size_type pos,
                                                  size_type n) const & {
    enforce<std::out_of_range>(pos <= size(), "");
    return basic_fbstring(data() + pos, n);
  }

  __attribute__((noinline)) size_type copy(E *s, size_type n,
                                           size_type pos = 0) const {
    enforce<std::out_of_range>(pos <= size(), "");
    size_type k = size() - pos;
    if (n < k)
      k = n;
    for (size_type i = 0; i < k; ++i)
      s[i] = data()[pos + i];
    return k;
  }
};

using fbstring = basic_fbstring<char>;
} // namespace folly

// FBDYN-LABEL: cir.func dso_local @_Z14guarded_substrRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEmm(
// FBDYN-NOT:     .nochk
// FBDYN:         6substrEmm(
// FBDYN:         cir.return
// FBCONST-LABEL: cir.func dso_local @_Z14guarded_substrRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEmm(
// FBCONST:         6substrEmm.nochk
folly::fbstring guarded_substr(const folly::fbstring &s, std::size_t pos,
                               std::size_t n) {
  if (pos <= s.size())
    return s.substr(pos, n);
  return {};
}

//--- fbs-dyn.cpp
struct Probe {
  Probe();
};
thread_local Probe probe;
#include "fbs.h"

//--- fbs-const.cpp
thread_local int probe = 3;
#include "fbs.h"

//--- lc.h
using size_t = __SIZE_TYPE__;
namespace std {
inline namespace __1 {
[[noreturn]] void __libcpp_verbose_abort(const char *, ...) noexcept;
#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(expr, msg)                         \
  (__builtin_expect(static_cast<bool>(expr), 1)                                \
       ? (void)0                                                               \
       : ((void)probe,                                                         \
          std::__libcpp_verbose_abort(                                         \
              "%s", "file:1: libc++ Hardening assertion failed: " msg "\n")))
template <class T> struct allocator {};
template <class T, class A = allocator<T>> class vector {
  T *__begin_, *__end_, *__cap_;

public:
  size_t size() const noexcept { return static_cast<size_t>(__end_ - __begin_); }
  const T &operator[](size_t i) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(i < size(), "vector[] index out of bounds");
    return __begin_[i];
  }
};
} // namespace __1
} // namespace std

// LCDYN-LABEL: cir.func dso_local @_Z7sum_vecRKNSt3__16vectorIiNS_9allocatorIiEEEE
// LCDYN-NOT:     .nochk
// LCDYN:         ixEm(
// LCDYN:         cir.return
// LCCONST-LABEL: cir.func dso_local @_Z7sum_vecRKNSt3__16vectorIiNS_9allocatorIiEEEE
// LCCONST:         ixEm.nochk(
int sum_vec(const std::vector<int> &v) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v[i];
  return sum;
}

//--- lc-dyn.cpp
struct Probe {
  Probe();
};
thread_local Probe probe;
#include "lc.h"

//--- lc-const.cpp
thread_local int probe = 3;
#include "lc.h"

