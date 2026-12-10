// RUN: split-file %s %t
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1 %t/guard.cpp -o - \
// RUN:   | FileCheck %s --check-prefix=GUARD
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1 -emit-cir %t/slice.cpp \
// RUN:   -o - | FileCheck %s --check-prefix=SLICE

// The structured inliner copies the access in a thread_local's wrapper into
// the caller, marked `tls_init`: it stands for the initializer, which can
// change any object it reaches. Such an access between a guard and an
// accessor, or before an fbstring method's own bounds check, keeps the check.
// A thread_local with a constant initializer runs nothing: its twin loses the
// check.

//--- guard.cpp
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

std::vector<int> gv;
struct Clearer {
  Clearer() { gv.clear(); }
};
thread_local Clearer tc;
thread_local int ti = 3;

// GUARD-LABEL: cir.func dso_local @_Z15neg_tls_betweenv
// GUARD:         cir.call @_ZTH2tc()
// GUARD-NOT:     .nochk
// GUARD:         cir.call @_ZNKSt6vectorIiSaIiEE5frontEv(
// GUARD:         cir.return
int neg_tls_between() {
  if (!gv.empty()) {
    (void)tc;
    return gv.front();
  }
  return 0;
}

// GUARD-LABEL: cir.func dso_local @_Z16tls_between_twinv
// GUARD:         cir.call @_ZNKSt6vectorIiSaIiEE5frontEv.nochk(
// GUARD:         cir.return
int tls_between_twin() {
  if (!gv.empty()) {
    (void)ti;
    return gv.front();
  }
  return 0;
}

//--- slice.cpp
namespace std {
using size_t = __SIZE_TYPE__;
struct out_of_range {
  explicit out_of_range(const char *);
};
template <class T> struct char_traits {};
template <class T> struct allocator {};
} // namespace std

struct Shrink { Shrink(); };
thread_local Shrink shrink;
thread_local int plain = 3;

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
    if (!condition)
      folly::throw_exception<Ex>(args...);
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
    (void)shrink;
    enforce<std::out_of_range>(pos <= size(), "");
    return basic_fbstring(data() + pos, n);
  }

  __attribute__((noinline)) size_type copy(E *s, size_type n,
                                           size_type pos = 0) const {
    (void)plain;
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

// SLICE-LABEL: cir.func dso_local @_Z14guarded_substrRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEmm(
// SLICE-NOT:     .nochk
// SLICE:         6substrEmm(
// SLICE:         cir.return
folly::fbstring guarded_substr(const folly::fbstring &s, std::size_t pos,
                               std::size_t n) {
  if (pos <= s.size())
    return s.substr(pos, n);
  return {};
}

// SLICE-LABEL: cir.func dso_local @_Z12guarded_copyRKN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEPcmm(
// SLICE:         4copyEPcmm.nochk(
std::size_t guarded_copy(const folly::fbstring &s, char *d, std::size_t n,
                         std::size_t pos) {
  if (pos <= s.size())
    return s.copy(d, n, pos);
  return 0;
}
