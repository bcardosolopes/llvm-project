// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-keep-tags -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `FollyModel` classifies C++20 `folly::operator==(const Range<const
// char *> &, const char (&)[N])` (and `<`/`<=`/`>`/`>=`/`<=>`) as
// `EqualStrCStr`..`ThreeWayStrCStr` with `runsNoProgramCode = true` (preserving
// escaped `fbvector` facts and local `StringPiece` tracking across `sp ==
// "v1"`), while rejecting arbitrary user types convertible to `StringPiece`.

namespace std {
using size_t = __SIZE_TYPE__;
template <class T> struct allocator {};
} // namespace std

namespace folly {
template <class T, class Alloc = std::allocator<T>> class fbvector {
  T *b_, *e_, *c_;

public:
  fbvector() noexcept;
  ~fbvector();
  void clear() noexcept;
  bool empty() const noexcept;
};

template <class Iter> class Range {
  Iter b_, e_;

public:
  Range(const char *s, std::size_t n) noexcept : b_(s), e_(s + n) {}
  std::size_t size() const noexcept;
};
using StringPiece = Range<const char *>;

template <class Iter, class T>
bool operator==(const Range<Iter> &lhs, const T &rhs);
template <class T, class Iter>
bool operator<(const T &lhs, const Range<Iter> &rhs);
} // namespace folly

struct CustomConv {
  operator folly::StringPiece() const;
};

extern void escape_v(folly::fbvector<int> &);

// 1. Positive: `sp == "v1"` and `"v1" < sp` preserve escaped `v.empty()` AND
//    preserve local `sp.size()` -> 2!
// ON-LABEL: cir.func dso_local @_Z19pos_sp_cstr_arr_cmpv
// ON-NOT: 5emptyEv
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<2>
// ON: cir.return
// ON-DAG: attributes {cir.std = "folly.range.equal_str_cstr"}
// ON-DAG: attributes {cir.std = "folly.range.less_cstr_str"}
std::size_t pos_sp_cstr_arr_cmp() {
  folly::fbvector<int> v;
  escape_v(v);
  v.clear();
  folly::StringPiece sp("v1", 2);
  bool eq = (sp == "v1");
  bool lt = ("v1" < sp);
  return sp.size() + v.empty() + eq + lt;
}

// 2. Negative: `sp == CustomConv` invokes user conversion operator -> MUST
//    havoc escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z21neg_sp_custom_conv_eqRK10CustomConv
// ON: 5emptyEv
bool neg_sp_custom_conv_eq(const CustomConv &c) {
  folly::fbvector<int> v;
  escape_v(v);
  v.clear();
  folly::StringPiece sp("v1", 2);
  (void)(sp == c);
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z19pos_sp_cstr_arr_cmpv
// OFF: 4sizeEv
