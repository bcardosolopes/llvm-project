// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// cir-libcxx-redundant-checks removes the length check of
// basic_string_view(const C *, size_t) at calls whose length is at most
// PTRDIFF_MAX, by sending them to a private copy of the constructor without
// the check, and keeps the checked constructor for every other call. The declarations below
// mirror libc++'s: the assertion macros expand as libc++ 19's do, and the
// checks sit in std:: functions with libc++'s parameter names and messages.

#define _LIBCPP_ASSERTION_HANDLER(message)                                     \
  __builtin_verbose_trap("libc++", message)
#define _LIBCPP_ASSERT(expression, message)                                    \
  (__builtin_expect(static_cast<bool>(expression), 1)                          \
       ? (void)0                                                               \
       : _LIBCPP_ASSERTION_HANDLER("assertion " #expression                    \
                                   " failed: " message "\n"))
#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(e, m) _LIBCPP_ASSERT(e, m)
#define _LIBCPP_ASSERT_VALID_INPUT_RANGE(e, m) _LIBCPP_ASSERT(e, m)
#define _LIBCPP_ASSERT_UNCATEGORIZED(e, m) _LIBCPP_ASSERT(e, m)
#define SWO_MESSAGE                                                            \
  "Would read out of bounds, does your comparator satisfy the strict-weak "    \
  "ordering requirement?"

using size_t = unsigned long;

namespace std {
inline namespace __1 {

template <class T> T &&move(T &t) { return static_cast<T &&>(t); }

// The shape of libc++'s unguarded scans in sort.h and nth_element.h.
template <class _Iter, class _Compare>
void __scan(_Iter __first, _Iter __last, _Compare __comp) {
  auto __pivot = std::move(*__first);
  do {
    ++__first;
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(__first != __last, SWO_MESSAGE);
  } while (__comp(*__first, __pivot));
}

// A scan that also holds a check of another kind.
template <class _Iter, class _Compare>
void __scan_mixed(_Iter __first, _Iter __last, _Compare __comp) {
  _LIBCPP_ASSERT_UNCATEGORIZED(__first != __last, "empty range");
  do {
    ++__first;
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(__first != __last, SWO_MESSAGE);
  } while (__comp(*__first, *__last));
}

template <class _Tp> struct less {
  bool operator()(const _Tp &__x, const _Tp &__y) const { return __x < __y; }
};

template <class = void, class = void> struct __less {};
template <> struct __less<void, void> {
  template <class _Tp, class _Up>
  bool operator()(const _Tp &__lhs, const _Up &__rhs) const {
    return __lhs < __rhs;
  }
};

template <class _CharT> struct basic_string_view {
  const _CharT *__data_;
  size_t __size_;
  basic_string_view(const _CharT *__s, size_t __len)
      : __data_(__s), __size_(__len) {
    _LIBCPP_ASSERT_VALID_INPUT_RANGE(
        __len <= 0x7fffffffffffffffUL,
        "string_view::string_view(_CharT *, size_t): length does not fit in "
        "difference_type");
  }
};
using string_view = basic_string_view<char>;

template <class _CharT> struct char_traits {};
template <class _CharT, class _Traits = char_traits<_CharT>>
struct basic_string {
  const _CharT *__p_;
  size_t __n_;
};
template <class _CharT, class _Traits>
bool operator<(const basic_string<_CharT, _Traits> &,
               const basic_string<_CharT, _Traits> &);

template <class _T1, class _T2> struct pair {
  _T1 first;
  _T2 second;
};
template <class _T1, class _T2>
bool operator<(const pair<_T1, _T2> &, const pair<_T1, _T2> &);

template <class... _Tp> struct tuple {};
template <class... _Tp> tuple<_Tp &...> tie(_Tp &...__t);
template <class... _Tp>
bool operator<(const tuple<_Tp...> &, const tuple<_Tp...> &);

template <class _Tp> struct vector {
  _Tp *__begin_;
  _Tp *__end_;
  size_t size() const { return __end_ - __begin_; }
  const _Tp *data() const { return __begin_; }
};

} // namespace __1
} // namespace std

std::string_view views(const std::vector<char> &v, const char *p, size_t n,
                       const char *e, unsigned u, int which) {
  if (which == 0)
    return std::string_view(v.data(), v.size());
  if (which == 1) {
    size_t len = v.size();
    return std::string_view(v.data(), len);
  }
  if (which == 2)
    return std::string_view(p, 5);
  if (which == 3)
    return std::string_view(p, u);
  if (which == 4)
    return std::string_view(p, e - p);
  return std::string_view(p, n);
}

// A size(), a local holding a size(), a constant and a zero-extended unsigned
// length reach a copy of the constructor without the check; a pointer
// difference and an unknown length reach the checked constructor.
// CHECK-LABEL: cir.func {{.*}}@_Z5viewsRKNSt3__16vectorIcEEPKcmS5_ji(
// CHECK:         cir.call @_ZNSt3__117basic_string_viewIcEC1EPKcm.nochk(
// CHECK:         cir.call @_ZNSt3__117basic_string_viewIcEC1EPKcm.nochk(
// CHECK:         cir.call @_ZNSt3__117basic_string_viewIcEC1EPKcm.nochk(
// CHECK:         cir.call @_ZNSt3__117basic_string_viewIcEC1EPKcm.nochk(
// CHECK:         cir.call @_ZNSt3__117basic_string_viewIcEC1EPKcm(
// CHECK:         cir.call @_ZNSt3__117basic_string_viewIcEC1EPKcm(

// The checked constructor keeps its check for the callers it cannot prove; its
// copy has none, and the copy of the complete-object constructor calls it.
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__117basic_string_viewIcEC2EPKcm(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}internal private {{.*}}@_ZNSt3__117basic_string_viewIcEC2EPKcm.nochk(
// CHECK-NOT:     "trap"
// CHECK:       cir.return
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__117basic_string_viewIcEC1EPKcm(
// CHECK:         cir.call @_ZNSt3__117basic_string_viewIcEC2EPKcm(
// CHECK-LABEL: cir.func {{.*}}internal private {{.*}}@_ZNSt3__117basic_string_viewIcEC1EPKcm.nochk(
// CHECK:         cir.call @_ZNSt3__117basic_string_viewIcEC2EPKcm.nochk(

// Without the option every trap stays.
// OFF-COUNT-1: "trap"
// OFF-NOT:      "trap"
// OFF-NOT:      nochk
