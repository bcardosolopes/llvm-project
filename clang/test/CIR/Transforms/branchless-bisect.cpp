// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-branchless-bisect -emit-cir %s -o - | FileCheck %s --check-prefixes=ON,COMMON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-branchless-bisect -emit-cir -DLIBCXX_LAYOUT %s -o - | FileCheck %s --check-prefixes=ON,COMMON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefixes=OFF,COMMON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-branchless-bisect -emit-cir %s -o - | FileCheck %s --check-prefixes=ON,COMMON,CXX23
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -clangir-structured-inline -mllvm -clangir-structured-inline-policy=loops -mllvm -cir-branchless-bisect -emit-cir %s -o - | FileCheck %s --check-prefixes=INL,COMMON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-branchless-bisect -emit-cir -DGOTO_MOCK %s -o - | FileCheck %s --check-prefixes=GOTO

// The mock library below is marked as a system header, as the real
// libstdc++ and libc++ headers are. Its iterators follow libstdc++
// (`__gnu_cxx::__normal_iterator`) or, with LIBCXX_LAYOUT, libc++
// (`std::__2::__wrap_iter`).
# 1 "mock_algorithm" 1 3
#ifdef LIBCXX_LAYOUT
namespace std { inline namespace __2 {
template <class P> struct __wrap_iter {
  P __i_;
  auto &operator*() const { return *__i_; }
  __wrap_iter operator+(long n) const { return {__i_ + n}; }
  friend long operator-(__wrap_iter a, __wrap_iter b) { return a.__i_ - b.__i_; }
  friend bool operator!=(__wrap_iter a, __wrap_iter b) { return a.__i_ != b.__i_; }
};
template <class T> struct vector {
  T *b, *e;
  using const_iterator = __wrap_iter<const T *>;
  const_iterator begin() const { return {b}; }
  const_iterator end() const { return {e}; }
};
} }
#define MOCK_STD_BEGIN namespace std { inline namespace __2 {
#define MOCK_STD_END } }
#else
namespace __gnu_cxx {
template <class P, class C> struct __normal_iterator {
  P _M_current;
  auto &operator*() const { return *_M_current; }
  __normal_iterator operator+(long n) const { return {_M_current + n}; }
  friend long operator-(__normal_iterator a, __normal_iterator b) {
    return a._M_current - b._M_current;
  }
  friend bool operator!=(__normal_iterator a, __normal_iterator b) {
    return a._M_current != b._M_current;
  }
};
}
namespace std {
template <class T> struct vector {
  T *b, *e;
  using const_iterator = __gnu_cxx::__normal_iterator<const T *, vector>;
  const_iterator begin() const { return {b}; }
  const_iterator end() const { return {e}; }
};
}
#define MOCK_STD_BEGIN namespace std {
#define MOCK_STD_END }
#endif

MOCK_STD_BEGIN
template <class T = void> struct less {
  bool operator()(const T &a, const T &b) const { return a < b; }
};
template <> struct less<void> {
  template <class A, class B> bool operator()(const A &a, const B &b) const {
    return a < b;
  }
};
template <class It, class T, class Cmp>
It lower_bound(It first, It last, const T &v, Cmp cmp) {
  long len = last - first;
  while (len > 0) {
    long half = len / 2;
    It mid = first + half;
    if (cmp(*mid, v)) {
      first = mid + 1;
      len -= half + 1;
    } else {
      len = half;
    }
  }
  return first;
}
template <class It, class T> It lower_bound(It first, It last, const T &v) {
#ifdef GOTO_MOCK
  // A body of several blocks whose later blocks use values of the first.
  long len = last - first;
loop:
  if (len <= 0)
    goto done;
  {
    long half = len / 2;
    It mid = first + half;
    if (*mid < v) {
      first = mid + 1;
      len -= half + 1;
    } else {
      len = half;
    }
  }
  goto loop;
done:
  return first;
#else
  return lower_bound(first, last, v, less<void>());
#endif
}
template <class It, class T, class Cmp>
It upper_bound(It first, It last, const T &v, Cmp cmp) {
  long len = last - first;
  while (len > 0) {
    long half = len / 2;
    It mid = first + half;
    if (!cmp(v, *mid)) {
      first = mid + 1;
      len -= half + 1;
    } else {
      len = half;
    }
  }
  return first;
}
template <class It, class T> It upper_bound(It first, It last, const T &v) {
  return upper_bound(first, last, v, less<void>());
}
template <class It, class T, class Cmp>
bool binary_search(It first, It last, const T &v, Cmp cmp) {
  It i = lower_bound(first, last, v, cmp);
  return i != last && !cmp(v, *i);
}
template <class It, class T> bool binary_search(It first, It last, const T &v) {
  return binary_search(first, last, v, less<void>());
}
MOCK_STD_END

// A lower_bound in a nested namespace of std, and an iterator record the
// pass does not know.
namespace std {
namespace __detail {
template <class It, class T> It lower_bound(It first, It last, const T &) {
  return last == first ? first : last;
}
} // namespace __detail
template <class P> struct __other_iter {
  P p;
  auto &operator*() const { return *p; }
  __other_iter operator+(long n) const { return {p + n}; }
  friend long operator-(__other_iter a, __other_iter b) { return a.p - b.p; }
  friend bool operator!=(__other_iter a, __other_iter b) { return a.p != b.p; }
};
} // namespace std
# 140 "branchless-bisect.cpp" 2

using LongVec = std::vector<long>;

// 1. Positive: lower_bound on vector iterators. The rewritten callee is a
// loop whose step is an unpredictable select.
// COMMON-LABEL: cir.func dso_local @_Z7pos_lbv
// ON: cir.call @__cir_bisect_
// OFF-NOT: __cir_bisect_
// COMMON: cir.return
// ON: cir.func {{.*}}internal {{.*}}@__cir_bisect_
// ON: cir.while
// ON: cir.select if {{.*}} {cir.unpredictable}
long pos_lbv(const LongVec &v, long x) {
  return std::lower_bound(v.begin(), v.end(), x) - v.begin();
}

// 2. Positive: upper_bound on pointers.
// COMMON-LABEL: cir.func dso_local @_Z6pos_ub
// ON: cir.call @__cir_bisect_
// COMMON: cir.return
const int *pos_ub(const int *a, long n, int x) {
  return std::upper_bound(a, a + n, x);
}

// 3. Positive: binary_search with std::less<unsigned>.
// COMMON-LABEL: cir.func dso_local @_Z6pos_bs
// ON: cir.call @__cir_bisect_
// COMMON: cir.return
bool pos_bs(const unsigned *a, long n, unsigned x) {
  return std::binary_search(a, a + n, x, std::less<unsigned>());
}

// 4. Positive: lower_bound with std::less<void>.
// COMMON-LABEL: cir.func dso_local @_Z12pos_lb_lessv
// ON: cir.call @__cir_bisect_
// COMMON: cir.return
long pos_lb_lessv(const LongVec &v, long x) {
  return std::lower_bound(v.begin(), v.end(), x, std::less<>()) - v.begin();
}

// 5. Negative: floating elements keep the branch.
// COMMON-LABEL: cir.func dso_local @_Z10neg_double
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const double *neg_double(const double *a, long n, double x) {
  return std::lower_bound(a, a + n, x);
}

// The library's three-argument lower_bound with several blocks (GOTO_MOCK)
// is replaced like any other; its old body is dropped whole.
// GOTO-LABEL: cir.func dso_local @_Z15pos_mixed_types
// GOTO: cir.call @__cir_bisect_
// GOTO: cir.return

// 6. Positive: an int value against long elements compares in long.
// COMMON-LABEL: cir.func dso_local @_Z15pos_mixed_types
// ON: cir.call @__cir_bisect_
// COMMON: cir.return
// ON: cir.func {{.*}}internal {{.*}}@__cir_bisect_
// ON: cir.cast integral {{.*}} : !s32i -> !s64i
// ON: cir.while
long pos_mixed_types(const LongVec &v, int x) {
  return std::lower_bound(v.begin(), v.end(), x) - v.begin();
}

// 7. Positive: a lambda comparator without calls or stores. The rewritten
// callee calls it.
// COMMON-LABEL: cir.func dso_local @_Z10pos_lambda
// ON: cir.call @__cir_bisect_
// COMMON: cir.return
// ON: cir.func {{.*}}internal {{.*}}@__cir_bisect_
// ON: cir.while
// ON: cir.call @_ZZ10pos_lambda
// ON: cir.select if {{.*}} {cir.unpredictable}
const long *pos_lambda(const long *a, long n, long x) {
  return std::lower_bound(a, a + n, x, [](long l, long r) { return l > r; });
}

// 8. Negative: enum elements.
enum class Color : int { Red, Green, Blue };
// COMMON-LABEL: cir.func dso_local @_Z8neg_enum
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const Color *neg_enum(const Color *a, long n, Color x) {
  return std::lower_bound(a, a + n, x);
}

// 9. Negative: bool elements.
// COMMON-LABEL: cir.func dso_local @_Z8neg_bool
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const bool *neg_bool(const bool *a, long n, bool x) {
  return std::lower_bound(a, a + n, x);
}

// 10. Positive: std::less<int> on long elements compares in int.
// COMMON-LABEL: cir.func dso_local @_Z14pos_less_other
// ON: cir.call @__cir_bisect_
// COMMON: cir.return
// ON: cir.func {{.*}}internal {{.*}}@__cir_bisect_
// ON: cir.cast integral {{.*}} : !s64i -> !s32i
const long *pos_less_other(const long *a, long n, long x) {
  return std::lower_bound(a, a + n, x, std::less<int>());
}

// 11. Negative: a more specialized std::lower_bound for pointers that is not
// in a system header. Overload resolution picks it.
MOCK_STD_BEGIN
template <class T>
const T *lower_bound(const T *first, const T *last, const T &) {
  return last == first ? first : last;
}
MOCK_STD_END
// COMMON-LABEL: cir.func dso_local @_Z13neg_user_func
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const long *neg_user_func(const long *a, long n, long x) {
  return std::lower_bound(a, a + n, x);
}

// 12. Negative: volatile elements.
// COMMON-LABEL: cir.func dso_local @_Z12neg_volatile
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const volatile int *neg_volatile(const volatile int *a, long n, int x) {
  return std::upper_bound(a, a + n, x);
}

// 13. Negative: a comparator with a floating compare.
// COMMON-LABEL: cir.func dso_local @_Z13neg_fp_lambda
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const long *neg_fp_lambda(const long *a, long n, long x) {
  return std::lower_bound(a, a + n, x,
                          [](long l, long r) { return (double)l < (double)r; });
}

// 14. Negative: a comparator that writes memory.
// COMMON-LABEL: cir.func dso_local @_Z12neg_counting
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const long *neg_counting(const long *a, long n, long x, long &count) {
  return std::lower_bound(a, a + n, x, [&count](long l, long r) {
    ++count;
    return l < r;
  });
}

// 15. Negative: a comparator that calls a function.
bool extLess(long, long);
// COMMON-LABEL: cir.func dso_local @_Z11neg_calling
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const long *neg_calling(const long *a, long n, long x) {
  return std::lower_bound(a, a + n, x,
                          [](long l, long r) { return extLess(l, r); });
}

// 16. Negative: record elements, even with a simple function object.
struct Rec {
  long key;
  float payload;
};
struct KeyLess {
  bool operator()(const Rec &a, long k) const { return a.key < k; }
  bool operator()(long k, const Rec &a) const { return k < a.key; }
};
// COMMON-LABEL: cir.func dso_local @_Z10neg_reckey
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const Rec *neg_reckey(const Rec *a, long n, long k) {
  return std::upper_bound(a, a + n, k, KeyLess());
}

// 17. Positive: binary_search with a function object on unsigned elements,
// passed by reference.
struct UnsignedGreater {
  bool operator()(const unsigned &a, const unsigned &b) const { return a > b; }
};
// COMMON-LABEL: cir.func dso_local @_Z10pos_ugreat
// ON: cir.call @__cir_bisect_
// COMMON: cir.return
bool pos_ugreat(const unsigned *a, long n, unsigned x) {
  return std::binary_search(a, a + n, x, UnsignedGreater());
}

// 18. Negative: a function object that is not trivially copyable.
struct CopyCounted {
  CopyCounted() = default;
  CopyCounted(const CopyCounted &);
  bool operator()(long l, long r) const { return l < r; }
};
// COMMON-LABEL: cir.func dso_local @_Z14neg_nontrivial
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const long *neg_nontrivial(const long *a, long n, long x) {
  return std::lower_bound(a, a + n, x, CopyCounted());
}

// 19. Negative: the library calls operator()(long, long); the pass must not
// call operator()(const int *, int), whose ClangIR signature also matches.
struct ConvCmp {
  bool operator()(long a, long b) const { return a > b; }
  bool operator()(const int *a, int b) const { return *a < b; }
};
bool useConv(const int *p, int b) { return ConvCmp{}(p, b); }
// COMMON-LABEL: cir.func dso_local @_Z8neg_conv
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const int *neg_conv(const int *a, long n, int x) {
  return std::lower_bound(a, a + n, x, ConvCmp{});
}

// 20. Negative: operator()(int &&, int) is not viable for an element.
struct RvalueCmp {
  bool operator()(long a, long b) const { return a > b; }
  bool operator()(int &&a, int b) const { return a < b; }
};
bool useRvalue(int b) { return RvalueCmp{}(3, b); }
// COMMON-LABEL: cir.func dso_local @_Z10neg_rvalue
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const int *neg_rvalue(const int *a, long n, int x) {
  return std::lower_bound(a, a + n, x, RvalueCmp{});
}

// 21. Negative: the library calls an operator() inherited from a base.
struct BaseCmp {
  bool operator()(int a, int b) const { return a > b; }
};
struct DerivedCmp : BaseCmp {
  using BaseCmp::operator();
  bool operator()(const int *a, int b) const { return *a < b; }
};
bool useDerived(const int *p, int b) { return DerivedCmp{}(p, b); }
// COMMON-LABEL: cir.func dso_local @_Z8neg_base
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const int *neg_base(const int *a, long n, int x) {
  return std::lower_bound(a, a + n, x, DerivedCmp{});
}

// 22. Negative: the library calls an operator() defined in another file; a
// template operator() with the same ClangIR signature is defined here.
struct DeclCmp {
  bool operator()(int a, int b) const;
  template <class A, class B> bool operator()(A a, B b) const { return a < b; }
};
bool useDecl() { return DeclCmp{}.operator()<int, int>(1, 2); }
// COMMON-LABEL: cir.func dso_local @_Z8neg_decl
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const int *neg_decl(const int *a, long n, int x) {
  return std::lower_bound(a, a + n, x, DeclCmp{});
}

// 23. Negative: the library calls through a conversion to a function
// pointer.
bool greaterInt(int a, int b) { return a > b; }
struct Surrogate {
  using F = bool (*)(int, int);
  operator F() const { return greaterInt; }
  bool operator()(const int *a, int b) const { return *a < b; }
};
bool useSurrogate(const int *p, int b) { return Surrogate{}(p, b); }
// COMMON-LABEL: cir.func dso_local @_Z13neg_surrogate
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const int *neg_surrogate(const int *a, long n, int x) {
  return std::lower_bound(a, a + n, x, Surrogate{});
}

#if __cplusplus > 202002L
// 24. Negative (C++23): the library calls a static operator().
struct StaticCmp {
  static bool operator()(int a, long b) { return a > b; }
  bool operator()(int a, long long b) const { return a < b; }
};
bool useStatic(int a) { return StaticCmp{}(a, 2LL); }
// CXX23-LABEL: cir.func dso_local @_Z10neg_static
// CXX23-NOT: __cir_bisect_
// CXX23: cir.return
const int *neg_static(const int *a, long n, long x) {
  return std::lower_bound(a, a + n, x, StaticCmp{});
}
#endif

// 25. Positive: a comparator aligned to 32 is copied into a slot with its
// own alignment, since its operator() may rely on it.
struct alignas(32) AlignedCmp {
  long k;
  bool operator()(int e, int v) const { return e + k < v; }
};
// COMMON-LABEL: cir.func dso_local @_Z11pos_aligned
// ON: cir.call @__cir_bisect_
// COMMON: cir.return
// ON: cir.func {{.*}}internal {{.*}}@__cir_bisect_
// ON: cir.alloca {{.*}}["__bisect_comp"] {alignment = 32 : i64}
const int *pos_aligned(const int *a, long n, int x, long k) {
  return std::lower_bound(a, a + n, x, AlignedCmp{k});
}

// 26. Negative: comparators that divide or assume.
// COMMON-LABEL: cir.func dso_local @_Z10neg_divide
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const int *neg_divide(const int *a, long n, int x) {
  return std::lower_bound(a, a + n, x,
                          [](int e, int v) { return 100 / e > v; });
}
// COMMON-LABEL: cir.func dso_local @_Z10neg_assume
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const int *neg_assume(const int *a, long n, int x) {
  return std::lower_bound(a, a + n, x, [](int e, int v) {
    __builtin_assume(e != 0);
    return e < v;
  });
}

// 27. Negative: std::less<volatile int> reads elements as volatile.
// COMMON-LABEL: cir.func dso_local @_Z12neg_vol_less
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const int *neg_vol_less(const int *a, long n, int x) {
  return std::lower_bound(a, a + n, x, std::less<volatile int>());
}

// 28. Negative: an explicit specialization of std::lower_bound in user code,
// a lower_bound in a nested namespace of std, and an iterator the pass does
// not know.
MOCK_STD_BEGIN
template <>
vector<short>::const_iterator
lower_bound<vector<short>::const_iterator, short>(
    vector<short>::const_iterator first, vector<short>::const_iterator,
    const short &) {
  return first;
}
MOCK_STD_END
// COMMON-LABEL: cir.func dso_local @_Z12neg_explicit
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
long neg_explicit(const std::vector<short> &v, short x) {
  return std::lower_bound(v.begin(), v.end(), x) - v.begin();
}
// COMMON-LABEL: cir.func dso_local @_Z10neg_nested
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const long *neg_nested(const long *a, long n, long x) {
  return std::__detail::lower_bound(a, a + n, x);
}
// COMMON-LABEL: cir.func dso_local @_Z14neg_other_iter
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
long neg_other_iter(long *a, long n, long x) {
  std::__other_iter<long *> b{a}, e{a + n};
  return std::lower_bound(b, e, x) - b;
}

// 29. A user specialization of std::less<long> is a function object, not
// the built-in `<`: the rewritten function calls its operator().
MOCK_STD_BEGIN
template <> struct less<long> {
  bool operator()(const long &a, const long &b) const { return a > b; }
};
MOCK_STD_END
// COMMON-LABEL: cir.func dso_local @_Z13pos_user_less
// ON: cir.call @__cir_bisect_
// COMMON: cir.return
// ON: cir.func {{.*}}internal {{.*}}@__cir_bisect_
// ON: cir.while
// ON: cir.call @_ZNKSt{{.*}}4lessIlEcl
const long *pos_user_less(const long *a, long n, long x) {
  return std::lower_bound(a, a + n, x, std::less<long>());
}

// 30. Negative: binary_search where comp(e, v) and comp(v, e) resolve to two
// different operator()s whose ClangIR signatures fit the other role.
struct SwapCmp {
  bool operator()(long &&a, int b) const { return a > b; }
  bool operator()(int &&a, long b) const { return false; }
};
// COMMON-LABEL: cir.func dso_local @_Z8neg_swap
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
bool neg_swap(const int *a, long n, long x) {
  return std::binary_search(a, a + n, x, SwapCmp{});
}

// 31. Negative: comp(e, v) resolves to an operator() declared here and
// defined in another file, comp(v, e) to a defined one.
struct SplitCmp {
  bool operator()(int &a, int b) const;
  bool operator()(const int &a, int b) const { return false; }
};
// COMMON-LABEL: cir.func dso_local @_Z9neg_split
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
bool neg_split(int *a, long n, int x) {
  return std::binary_search(a, a + n, x, SplitCmp{});
}

// 32. Negative: a function object with a conversion to a function pointer.
struct ConvertibleCmp {
  using F = bool (*)(int, int);
  operator F() const { return greaterInt; }
  bool operator()(int a, int b) const { return a < b; }
};
// COMMON-LABEL: cir.func dso_local @_Z15neg_convertible
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
const int *neg_convertible(const int *a, long n, int x) {
  return std::lower_bound(a, a + n, x, ConvertibleCmp{});
}

#if __cplusplus > 202002L
// 33. Negative (C++23): comp(e, v) resolves to an explicit-object
// operator(), comp(v, e) to an ordinary one.
struct ExplicitObjectCmp {
  bool operator()(this ExplicitObjectCmp, int &a, int b) { return a > b; }
  bool operator()(const int &a, int b) const { return false; }
};
// CXX23-LABEL: cir.func dso_local @_Z16neg_explicit_obj
// CXX23-NOT: __cir_bisect_
// CXX23: cir.return
bool neg_explicit_obj(int *a, long n, int x) {
  return std::binary_search(a, a + n, x, ExplicitObjectCmp{});
}
#endif

// 34. Negative, also with the structured inliner on: comp(e, v) and
// comp(v, e) resolve to two operator()s with the same ClangIR signature. The
// pass runs before any inliner, so it sees both calls.
struct SwapSameCmp {
  bool operator()(long long &&a, long b) const { return a > b; }
  bool operator()(long &&a, long long b) const { return false; }
};
// COMMON-LABEL: cir.func dso_local @_Z12neg_swap_inl
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
bool neg_swap_inl(const long *a, long n, long long x) {
  return std::binary_search(a, a + n, x, SwapSameCmp{});
}

// 35. Positive with the structured inliner on: the pass ran first.
// INL-LABEL: cir.func dso_local @_Z10pos_inline
// INL: cir.call @__cir_bisect_
// INL: cir.return
const long *pos_inline(const long *a, long n, long x) {
  return std::lower_bound(a, a + n, x, [](long l, long r) { return l < r; });
}

// 36. Negative: the order of vetting. The comparator's two operator()
// overloads are the one lower_bound calls (comp(*it, v) on a non-const
// element) and the one binary_search adds (comp(v, *it)). The address taken
// first queues binary_search's body ahead of its only call site, which is in
// an inline function, so the pass reaches binary_search's own call to
// lower_bound first. binary_search calls both overloads and is not taken.
struct TwoOps {
  bool operator()(int &a, const int &b) const { return a < b; }
  bool operator()(const int &a, int &b) const { return a > b; }
};
auto *const kTwoOpsBinarySearch = &std::binary_search<int *, int, TwoOps>;
// COMMON-LABEL: cir.func {{.*}}@_Z16later_two_ops_bsPili
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
inline bool later_two_ops_bs(int *a, long n, int x) {
  return std::binary_search(a, a + n, x, TwoOps{});
}
bool neg_two_ops_bs(int *a, long n, int x) { return later_two_ops_bs(a, n, x); }

// 37. Negative: the library calls a function the pass cannot read. With an
// explicit instantiation declaration, binary_search's call to lower_bound
// goes to a declaration, so the pass cannot see which operator() it uses
// (comp(*it, v) picks the first overload) and does not take binary_search.
struct TwoOpsExtern {
  bool operator()(int &a, const int &b) const { return a < b; }
  bool operator()(const int &a, int &b) const { return a + 1 < b; }
};
namespace std {
extern template int *lower_bound<int *, int, TwoOpsExtern>(int *, int *,
                                                           const int &,
                                                           TwoOpsExtern);
}
// COMMON-LABEL: cir.func dso_local @_Z18neg_two_ops_externPili
// COMMON-NOT: __cir_bisect_
// COMMON: cir.return
bool neg_two_ops_extern(int *a, long n, int x) {
  return std::binary_search(a, a + n, x, TwoOpsExtern{});
}
