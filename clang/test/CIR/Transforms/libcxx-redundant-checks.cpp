// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// cir-libcxx-redundant-checks removes the sort and nth_element guards that a
// strict-weak-order comparator makes redundant and keeps every other trap. The declarations below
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

// Not libc++: the same check outside std stays.
template <class _Iter, class _Compare>
void user_scan(_Iter __first, _Iter __last, _Compare __comp) {
  do {
    ++__first;
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(__first != __last, SWO_MESSAGE);
  } while (__comp(*__first, *__last));
}

struct S {
  int key;
  long other;
  float f;
};

struct UserMove {
  int key;
  UserMove(UserMove &&o) : key(o.key + 1) {}
};

struct ByKey {
  bool operator()(const S &a, const S &b) const { return a.key < b.key; }
};
struct ByKeyDesc {
  bool operator()(const S &a, const S &b) const { return b.key < a.key; }
};
struct ByPtrKey {
  bool operator()(const S *a, const S *b) const { return a->key > b->key; }
};
struct ByFloat {
  bool operator()(const S &a, const S &b) const { return a.f < b.f; }
};
struct ByLessEqual {
  bool operator()(const S &a, const S &b) const { return a.key <= b.key; }
};
struct ByTwoFields {
  bool operator()(const S &a, const S &b) const { return a.key < b.other; }
};
struct ByMovedKey {
  bool operator()(const UserMove &a, const UserMove &b) const {
    return a.key < b.key;
  }
};
struct G {
  int k;
  int other;
  std::basic_string<char> name;
  int key() const { return k; }
  int sum() const { return k + other; }
  virtual int vkey() const { return k; }
};
struct ByGetter {
  bool operator()(const G &a, const G &b) const { return a.key() < b.key(); }
};
struct ByVirtualGetter {
  bool operator()(const G &a, const G &b) const { return a.vkey() < b.vkey(); }
};
struct ByComputedGetter {
  bool operator()(const G &a, const G &b) const { return a.sum() < b.sum(); }
};
struct ByName {
  bool operator()(const G &a, const G &b) const { return a.name < b.name; }
};
struct ByTie {
  bool operator()(const G &a, const G &b) const {
    return std::tie(a.k, a.other) < std::tie(b.k, b.other);
  }
};
struct ByTieMixed {
  bool operator()(const G &a, const G &b) const {
    return std::tie(a.k, b.other) < std::tie(b.k, a.other);
  }
};
// An enumeration whose order is the user's: std's pair and tuple compare it
// with that, which need not be a strict weak order.
enum class Prio { Low, High };
bool operator<(Prio a, Prio b) { return int(a) <= int(b); }
struct GE {
  Prio e;
  int k;
};
struct ByEnumPair {
  bool operator()(const std::pair<Prio, int> &a,
                  const std::pair<Prio, int> &b) const {
    return a < b;
  }
};
struct ByEnumTie {
  bool operator()(const GE &a, const GE &b) const {
    return std::tie(a.e, a.k) < std::tie(b.e, b.k);
  }
};
// A string of an enumeration may take its order from the user's char_traits.
enum Ch : char { ChA, ChB };
struct GS {
  std::basic_string<Ch> s;
};
struct ByEnumString {
  bool operator()(const GS &a, const GS &b) const { return a.s < b.s; }
};
// A plain enumeration under the built-in operator is still a key.
enum Plain { P0, P1 };
struct GP {
  Plain p;
};
struct ByPlainEnum {
  bool operator()(const GP &a, const GP &b) const { return a.p < b.p; }
};
struct TwoCallOperators {
  bool operator()(const S &a, const S &b) const { return a.key < b.key; }
  bool operator()(S &a, S &b) const { return a.key > b.key; }
};

void sorts(S *s, S **p, int *ints, UserMove *u, bool (*fn)(int, int),
           const int *keys, G *g, std::basic_string<char> *strs,
           std::pair<int, int> *pi, std::pair<float, int> *pf,
           std::pair<Prio, int> *pe, GE *ge, GP *gp, GS *gs) {
  std::__scan(s, s + 8, ByKey());
  std::__scan(s, s + 8, ByKeyDesc());
  std::__scan(p, p + 8, ByPtrKey());
  std::__scan(s, s + 8, [](const S &a, const S &b) { return a.key < b.key; });
  std::__scan(ints, ints + 8, std::less<int>());
  std::__scan(ints, ints + 8, std::__less<>());
  std::__scan(s, s + 8, ByFloat());
  std::__scan(s, s + 8, ByLessEqual());
  std::__scan(s, s + 8, ByTwoFields());
  std::__scan(u, u + 8, ByMovedKey());
  std::__scan(s, s + 8, TwoCallOperators());
  std::__scan(ints, ints + 8, fn);
  std::__scan(ints, ints + 8,
              [keys](int a, int b) { return keys[a] < keys[b]; });
  std::__scan_mixed(s, s + 8, ByKey());
  user_scan(s, s + 8, ByKey());
  std::__scan(g, g + 8, ByGetter());
  std::__scan(g, g + 8, ByName());
  std::__scan(strs, strs + 8, std::__less<>());
  std::__scan(pi, pi + 8, std::__less<>());
  std::__scan(g, g + 8, ByTie());
  std::__scan(g, g + 8, ByVirtualGetter());
  std::__scan(g, g + 8, ByComputedGetter());
  std::__scan(pf, pf + 8, std::__less<>());
  std::__scan(g, g + 8, ByTieMixed());
  std::__scan(pe, pe + 8, ByEnumPair());
  std::__scan(ge, ge + 8, ByEnumTie());
  std::__scan(gp, gp + 8, ByPlainEnum());
  std::__scan(gs, gs + 8, ByEnumString());
}

// The instantiations print in reverse order of first use.

// A string of an enumeration: the guard stays.
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP2GS12ByEnumStringEEvT_S4_T0_(
// CHECK:         "trap"

// An enumeration with the user's own order inside std::tie or a pair: the
// guard stays. A plain enumeration under the built-in operator loses it.
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP2GP11ByPlainEnumEEvT_S4_T0_(
// CHECK-NOT:     "trap"
// CHECK:       cir.return
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP2GE9ByEnumTieEEvT_S4_T0_(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIPNS_4pairI4PrioiEE10ByEnumPairEEvT_S6_T0_(
// CHECK:         "trap"

// Two parameters mixed inside std::tie, a pair with a floating-point member, a
// getter that computes and a virtual getter: the guard stays.
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1G10ByTieMixedEEvT_S4_T0_(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIPNS_4pairIfiEENS_6__lessIvvEEEEvT_S6_T0_(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1G16ByComputedGetterEEvT_S4_T0_(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1G15ByVirtualGetterEEvT_S4_T0_(
// CHECK:         "trap"

// std::tie of keys, a pair of integers, strings, a string member and a getter
// that returns a member: the guard goes.
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1G5ByTieEEvT_S4_T0_(
// CHECK-NOT:     "trap"
// CHECK:       cir.return
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIPNS_4pairIiiEENS_6__lessIvvEEEEvT_S6_T0_(
// CHECK-NOT:     "trap"
// CHECK:       cir.return
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIPNS_12basic_stringIcNS_11char_traitsIcEEEENS_6__lessIvvEEEEvT_S8_T0_(
// CHECK-NOT:     "trap"
// CHECK:       cir.return
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1G6ByNameEEvT_S4_T0_(
// CHECK-NOT:     "trap"
// CHECK:       cir.return
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1G8ByGetterEEvT_S4_T0_(
// CHECK-NOT:     "trap"
// CHECK:       cir.return

// User code keeps its check, and a function with a check of another kind
// keeps both.
// CHECK-LABEL: cir.func {{.*}}@_Z9user_scanIP1S5ByKeyEvT_S3_T0_(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__112__scan_mixedIP1S5ByKeyEEvT_S4_T0_(
// CHECK:         "trap"
// CHECK:         "trap"

// Captured state, a function pointer, two call operators, a key that a
// user-provided move changes, two different fields, `<=` and floating point:
// the guard stays.
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIPiZ5sorts{{.*}}$_1EEvT_{{.*}}(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIPiPFbiiEEEvT_S4_T0_(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1S16TwoCallOperatorsEEvT_S4_T0_(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP8UserMove10ByMovedKeyEEvT_S4_T0_(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1S11ByTwoFieldsEEvT_S4_T0_(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1S11ByLessEqualEEvT_S4_T0_(
// CHECK:         "trap"
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1S7ByFloatEEvT_S4_T0_(
// CHECK:         "trap"

// Key comparisons: the guard goes.
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIPiNS_6__lessIvvEEEEvT_S4_T0_(
// CHECK-NOT:     "trap"
// CHECK:       cir.return
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIPiNS_4lessIiEEEEvT_S4_T0_(
// CHECK-NOT:     "trap"
// CHECK:       cir.return
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1SZ5sorts{{.*}}$_0EEvT_{{.*}}(
// CHECK-NOT:     "trap"
// CHECK:       cir.return
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIPP1S8ByPtrKeyEEvT_S5_T0_(
// CHECK-NOT:     "trap"
// CHECK:       cir.return
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1S9ByKeyDescEEvT_S4_T0_(
// CHECK-NOT:     "trap"
// CHECK:       cir.return
// CHECK-LABEL: cir.func {{.*}}@_ZNSt3__16__scanIP1S5ByKeyEEvT_S4_T0_(
// CHECK-NOT:     "trap"
// CHECK:       cir.return

// Without the option every trap stays.
// OFF-COUNT-29: "trap"
// OFF-NOT:      "trap"
// OFF-NOT:      nochk
