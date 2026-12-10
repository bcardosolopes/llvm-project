// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt` folds `folly::StringPiece` (`folly::Range<const
// char *>`) `startsWith`, `endsWith`, `starts_with`, `ends_with`, and
// `contains` for `const char &` (temporary or `static constexpr char`),
// `const char *`, and `const StringPiece &` arguments, while leaving
// custom-comparator 2-arg `startsWith` and mutable `char` args untouched.

namespace folly {
using size_t = __SIZE_TYPE__;
template <class Iter> class Range {
  Iter b_, e_;

public:
  using value_type = char;
  using const_range_type = Range<const char *>;
  Range() : b_(nullptr), e_(nullptr) {}
  Range(const char *s) : b_(s), e_(s) {
    while (*e_)
      ++e_;
  }
  Range(const char *s, size_t n) : b_(s), e_(s + n) {}
  bool startsWith(const const_range_type &other) const;
  bool startsWith(const value_type &c) const;
  template <class Comp>
  bool startsWith(const const_range_type &other, Comp &&eq) const;
  bool endsWith(const const_range_type &other) const;
  bool endsWith(const value_type &c) const;
  bool starts_with(const value_type &c) const;
  bool ends_with(const value_type &c) const;
  bool contains(const value_type &c) const;
  bool contains(const const_range_type &other) const;
  size_t size() const noexcept;
  bool empty() const noexcept;
  size_t find(const value_type &c) const;
  size_t find(const value_type &c, size_t pos) const;
  size_t rfind(const value_type &c) const;
  size_t find(const char *s, size_t pos, size_t n) const;
  size_t find_first_of(const const_range_type &needles) const;
  const char &front() const;
  const char &front();
  const char &back() const;
  const char &back();
  const char &operator[](size_t i) const;
  const char &operator[](size_t i);
  int compare(const const_range_type &o) const;
};
template <class Iter> bool operator==(const Range<Iter> &a, const Range<Iter> &b);
template <class Iter> bool operator<(const Range<Iter> &a, const Range<Iter> &b);
template <class Iter> bool operator<=(const Range<Iter> &a, const Range<Iter> &b);
template <class Iter> bool operator>(const Range<Iter> &a, const Range<Iter> &b);
template <class Iter> bool operator>=(const Range<Iter> &a, const Range<Iter> &b);
using StringPiece = Range<const char *>;
} // namespace folly

static constexpr char kSlash = '/';

// 1. Positive: `startsWith`/`endsWith`/`starts_with`/`ends_with`/`contains` on
//    `const char &` (both literal temporary and `static constexpr char`).
// ON-LABEL: cir.func dso_local @_Z18pos_sp_char_checks
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE10startsWith
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE8endsWith
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE11starts_with
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE9ends_with
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE8contains
// OFF-LABEL: cir.func dso_local @_Z18pos_sp_char_checks
// OFF: cir.call @_ZNK5folly5RangeIPKcE10startsWith
int pos_sp_char_checks() {
  folly::StringPiece sp("/api/v2/users", 13);
  int r = 0;
  r += sp.startsWith(kSlash);
  r += sp.endsWith('s');
  r += sp.starts_with('/');
  r += sp.ends_with('z');
  r += sp.contains('v');
  return r;
}

// 2. Positive: `startsWith`/`endsWith`/`contains` with `const StringPiece &`.
// ON-LABEL: cir.func dso_local @_Z19pos_sp_range_checks
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE10startsWith
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE8endsWith
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE8contains
int pos_sp_range_checks() {
  folly::StringPiece sp("https://mars.org/ok", 19);
  folly::StringPiece pref("https://", 8);
  folly::StringPiece suff("/ok", 3);
  folly::StringPiece mid("mars", 4);
  return sp.startsWith(pref) + sp.endsWith(suff) + sp.contains(mid);
}

// 3. Positive: empty `StringPiece` folds `startsWith(unknown_char)` -> `false`,
//    and short `StringPiece` folds `startsWith(longer)` -> `false`.
// ON-LABEL: cir.func dso_local @_Z21pos_sp_empty_and_size
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE10startsWith
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE8endsWith
int pos_sp_empty_and_size(const char &unknownCh) {
  folly::StringPiece empty;
  folly::StringPiece shortSp("ab", 2);
  folly::StringPiece longSp("abcdef", 6);
  return empty.startsWith(unknownCh) + shortSp.endsWith(longSp);
}

// 4. Negative: mutable non-constant `const char &`, runtime buffer view, and
//    2-arg custom-comparator `startsWith(other, eq)` MUST NOT fold.
struct WeirdEq {
  bool operator()(char a, char b) const;
};
// ON-LABEL: cir.func dso_local @_Z21neg_sp_runtime_and_eq
// ON: cir.call @_ZNK5folly5RangeIPKcE10startsWithERS1_
// ON: cir.call @_ZNK5folly5RangeIPKcE10startsWithI7WeirdEqEEbRKS3_OT_
int neg_sp_runtime_and_eq(char c) {
  folly::StringPiece sp("hello", 5);
  folly::StringPiece p("he", 2);
  return sp.startsWith(c) + sp.startsWith(p, WeirdEq{});
}

// ON-LABEL: cir.func dso_local @_Z16neg_mut_buf_view
// ON: cir.call @_ZNK5folly5RangeIPKcE10startsWithERS1_
int neg_mut_buf_view(const char *runtimeBuf) {
  folly::StringPiece sp(runtimeBuf, 5);
  return sp.startsWith('h');
}

// 5. Negative: interposable `weak` const char global MUST NOT fold!
__attribute__((weak)) extern const char kWeakSlash = '/';
// ON-LABEL: cir.func dso_local @_Z20neg_weak_global_char
// ON: cir.call @_ZNK5folly5RangeIPKcE10startsWithERS1_
int neg_weak_global_char() {
  folly::StringPiece sp("/api", 4);
  return sp.startsWith(kWeakSlash);
}

// 6. Positive: `size`, `empty`, `find`, `rfind`, and `find_first_of` fold on
//    local literal-backed `folly::StringPiece`!
// ON-LABEL: cir.func dso_local @_Z22pos_sp_size_empty_find
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE4sizeEv
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE5emptyEv
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE4find
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE5rfind
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE13find_first_of
folly::size_t pos_sp_size_empty_find() {
  folly::StringPiece sp("https://mars.org/api", 20);
  folly::StringPiece seps(":/", 2);
  return sp.size() + sp.empty() + sp.find(kSlash) + sp.find('/', 8) +
         sp.rfind('/') + sp.find("marsX", 0, 4) + sp.find_first_of(seps);
}

// 7. Negative: `find` with runtime `pos` or runtime buffer stays unfolded!
// ON-LABEL: cir.func dso_local @_Z21neg_sp_find_nonconst_
// ON: cir.call @_ZNK5folly5RangeIPKcE4findERS1_m
// ON: cir.call @_ZNK5folly5RangeIPKcE4findERS1_
folly::size_t neg_sp_find_nonconst_(const char *runtimeBuf, folly::size_t pos) {
  folly::StringPiece sp("hello", 5);
  folly::StringPiece rt(runtimeBuf, 5);
  return sp.find('l', pos) + rt.find('h');
}

// 8. Positive: `front`, `back`, `operator[]` (const & non-const), and
//    `compare` (exact 0 or sign-tested against 0) fold on local char views!
// ON-LABEL: cir.func dso_local @_Z20pos_sp_chars_comparev
// ON-NOT: cir.call @_ZN5folly5RangeIPKcE5frontEv
// ON-NOT: cir.call @_ZN5folly5RangeIPKcE4backEv
// ON-NOT: cir.call @_ZN5folly5RangeIPKcEixEm
// ON-NOT: cir.call @_ZNK5folly5RangeIPKcE7compareERKS3_
int pos_sp_chars_compare() {
  folly::StringPiece sp("mars", 4);
  folly::StringPiece eq("mars", 4);
  folly::StringPiece hi("zeta", 4);
  int eqCmp = sp.compare(eq);
  int lt = sp.compare(hi) < 0 ? 1 : 0;
  return (int)sp.front() + (int)sp.back() + (int)sp[1] + eqCmp + lt;
}

// 9. Negative: non-sign-tested unequal `compare` return magnitude & OOB index
//    (`sp[4]` == size) MUST stay unfolded!
// ON-LABEL: cir.func dso_local @_Z24neg_sp_compare_mag_and_i
// ON: cir.call @_ZNK5folly5RangeIPKcE7compareERKS3_
// ON: cir.call @_ZN5folly5RangeIPKcEixEm
int neg_sp_compare_mag_and_i() {
  folly::StringPiece sp("mars", 4);
  folly::StringPiece hi("zeta", 4);
  return sp.compare(hi) + (int)sp[4];
}

// 10. Positive: free relational operators (`==`, `<`, `<=`, `>`, `>=`) fold on
//     local literal-backed char views and disjoint/empty size intervals!
// ON-LABEL: cir.func dso_local @_Z13pos_sp_relopsPKcS0_
// ON-NOT: cir.call @_ZN5follyeqIPKcEEbRKNS_5RangeIT_EES7_
// ON-NOT: cir.call @_ZN5follyltIPKcEEbRKNS_5RangeIT_EES7_
// ON-NOT: cir.call @_ZN5follyleIPKcEEbRKNS_5RangeIT_EES7_
// ON-NOT: cir.call @_ZN5follygtIPKcEEbRKNS_5RangeIT_EES7_
// ON-NOT: cir.call @_ZN5follygeIPKcEEbRKNS_5RangeIT_EES7_
int pos_sp_relops(const char *p1, const char *p2) {
  folly::StringPiece a("alpha", 5);
  folly::StringPiece b("beta", 4);
  folly::StringPiece empty;
  folly::StringPiece rt4(p1, 4);
  folly::StringPiece rt8(p2, 8);
  return (a == b) + (a < b) + (a <= b) + (b > a) + (b >= a) +
         (rt4 == rt8) + (empty < rt4) + (rt4 > empty);
}

// 11. Negative: equal-length runtime views stay unfolded!
// ON-LABEL: cir.func dso_local @_Z17neg_sp_relop_samePKcS0_
// ON: cir.call @_ZN5follyeqIPKcEEbRKNS_5RangeIT_EES7_
bool neg_sp_relop_same(const char *p1, const char *p2) {
  folly::StringPiece a(p1, 4);
  folly::StringPiece b(p2, 4);
  return a == b;
}
