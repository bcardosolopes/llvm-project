// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -mllvm -cir-std-model-folly %s -o - \
// RUN:   | FileCheck %s --check-prefix=TAGS
//
// RUN: %clang -target x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-std-tags-fat \
// RUN:   -mllvm -cir-std-model-folly -c %s -o %t.stage.o
// RUN: llvm-objcopy --dump-section=.cir=%t.stage.cir %t.stage.o /dev/null
// RUN: cir-opt %t.stage.cir | FileCheck %s --check-prefix=STAGE
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o - \
// RUN:   | FileCheck %s --check-prefix=OPT
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=OFF
//
// Verifies `FollyModel` parity with `GlibcxxModel` / `LibcxxModel` for
// `folly::Range<T *>` (`StringPiece`, `Range<const int *>`):
// - classifies `CtorDefault`, `CtorCopy`, `CtorCStr`, `CtorCStrLen`,
//   `CtorOther`, `Dtor`, `CopyAssign`, `Clear`, `CompareView`, and non-member
//   `EqualViewView`..`ThreeWayViewView` for `Range<const char *>`;
// - preserves escaped `folly::fbvector` facts across `Range` ctors, copy
//   assignment, `clear()`, `compare()`, and const view comparisons;
// - rejects non-const lvalue-ref `operator==` and `Range<User *>::operator==`.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class T> struct allocator {};
} // namespace __1
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  constexpr Range() noexcept : b_(nullptr), e_(nullptr) {}
  constexpr Range(const Range &o) noexcept : b_(o.b_), e_(o.e_) {}
  constexpr Range(Iter s, Iter e) noexcept : b_(s), e_(e) {}
  constexpr Range(Iter s, size_t n) noexcept : b_(s), e_(s + n) {}
  constexpr Range(const char *s) noexcept : b_(s), e_(s) {}
  ~Range() noexcept {}
  Range &operator=(const Range &o) noexcept {
    b_ = o.b_;
    e_ = o.e_;
    return *this;
  }
  void clear() noexcept {
    b_ = nullptr;
    e_ = nullptr;
  }
  size_t size() const noexcept { return static_cast<size_t>(e_ - b_); }
  bool empty() const noexcept { return b_ == e_; }
  int compare(const Range &o) const noexcept;
};

template <class Iter>
bool operator==(const Range<Iter> &a, const Range<Iter> &b) noexcept;
template <class Iter>
bool operator<(const Range<Iter> &a, const Range<Iter> &b) noexcept;
template <class Iter>
bool operator<=(const Range<Iter> &a, const Range<Iter> &b) noexcept;
template <class Iter>
bool operator>(const Range<Iter> &a, const Range<Iter> &b) noexcept;
template <class Iter>
bool operator>=(const Range<Iter> &a, const Range<Iter> &b) noexcept;
template <class Iter>
int operator<=>(const Range<Iter> &a, const Range<Iter> &b) noexcept;

// Non-const lvalue-ref overload must NOT be classified as EqualViewView.
bool operator==(Range<const char *> &a, Range<const char *> &b) noexcept;

template <class T, class Alloc = std::allocator<T>> class fbvector {
  T *b_;
  T *e_;
  T *z_;

public:
  fbvector() noexcept : b_(nullptr), e_(nullptr), z_(nullptr) {}
  ~fbvector() noexcept;
  void clear() noexcept { e_ = b_; }
  bool empty() const noexcept { return b_ == e_; }
};
} // namespace folly

struct User {
  int v;
};

extern void escape_vec(folly::fbvector<int> &);

// 1. Tags on Range ctors, dtor, copy_assign, clear, compare, and view ops.
// TAGS-DAG: @_ZN5folly5RangeIPKcEC1Ev({{.*}}cir.std = "folly.range.ctor_default"
// TAGS-DAG: @_ZN5folly5RangeIPKcEC1ERKS3_({{.*}}cir.std = "folly.range.ctor_copy"
// TAGS-DAG: @_ZN5folly5RangeIPKcEC1ES2_({{.*}}cir.std = "folly.range.ctor_cstr"
// TAGS-DAG: @_ZN5folly5RangeIPKcEC1ES2_m({{.*}}cir.std = "folly.range.ctor_cstr_len"
// TAGS-DAG: @_ZN5folly5RangeIPKcEC1ES2_S2_({{.*}}cir.std = "folly.range.ctor_other"
// TAGS-DAG: @_ZN5folly5RangeIPKcED1Ev({{.*}}cir.std = "folly.range.dtor"
// TAGS-DAG: @_ZN5folly5RangeIPKcEaSERKS3_({{.*}}cir.std = "folly.range.copy_assign"
// TAGS-DAG: @_ZN5folly5RangeIPKcE5clearEv({{.*}}cir.std = "folly.range.clear"
// TAGS-DAG: @_ZNK5folly5RangeIPKcE7compareERKS3_({{.*}}cir.std = "folly.range.compare_view"
// TAGS-DAG: @_ZN5folly5RangeIPKiEC1ES2_m({{.*}}cir.std = "folly.range.ctor_cstr_len"
// TAGS-DAG: @_ZN5follyeqIPKcEEbRKNS_5RangeIT_EES7_({{.*}}cir.std = "folly.range.equal_view_view"
// TAGS-DAG: @_ZN5follyltIPKcEEbRKNS_5RangeIT_EES7_({{.*}}cir.std = "folly.range.less_view_view"
// TAGS-DAG: @_ZN5follyleIPKcEEbRKNS_5RangeIT_EES7_({{.*}}cir.std = "folly.range.less_eq_view_view"
// TAGS-DAG: @_ZN5follygtIPKcEEbRKNS_5RangeIT_EES7_({{.*}}cir.std = "folly.range.greater_view_view"
// TAGS-DAG: @_ZN5follygeIPKcEEbRKNS_5RangeIT_EES7_({{.*}}cir.std = "folly.range.greater_eq_view_view"
// TAGS-NOT: @_ZN5follyeqERNS_5RangeIPKcEES4_({{.*}}cir.std =
// TAGS-NOT: @_ZN5follyeqIP4UserEEbRKNS_5RangeIT_EES7_({{.*}}cir.std =
//
// 2. Stage tags include `three_way_view_view`; negatives stay untagged.
// STAGE-DAG: @_ZN5folly5RangeIPKcEC{{[12]}}Ev({{.*}}cir.std = "folly.range.ctor_default"
// STAGE-DAG: @_ZN5folly5RangeIPKcEC{{[12]}}ES2_({{.*}}cir.std = "folly.range.ctor_cstr"
// STAGE-DAG: @_ZN5folly5RangeIPKcEC{{[12]}}ES2_m({{.*}}cir.std = "folly.range.ctor_cstr_len"
// STAGE-DAG: @_ZN5folly5RangeIPKcED{{[12]}}Ev({{.*}}cir.std = "folly.range.dtor"
// STAGE-DAG: @_ZN5folly5RangeIPKcE5clearEv({{.*}}cir.std = "folly.range.clear"
// STAGE-DAG: @_ZN5follyssIPKcEEiRKNS_5RangeIT_EES7_({{.*}}cir.std = "folly.range.three_way_view_view"
// STAGE-NOT: @_ZN5follyeqERNS_5RangeIPKcEES4_({{.*}}cir.std =
// STAGE-NOT: @_ZN5follyeqIP4UserEEbRKNS_5RangeIT_EES7_({{.*}}cir.std =
int tag_exercise(const int *ip, const folly::Range<User *> &ur) {
  folly::Range<const char *> e;
  folly::Range<const char *> a("hello");
  folly::Range<const char *> b("abcdef", 4);
  folly::Range<const char *> c(a);
  folly::Range<const char *> two("a", "b");
  folly::Range<const int *> ir(ip, 7);
  e = b;
  e.clear();
  const auto &ca = a;
  const auto &cb = b;
  int r = (ca == cb) + (ca < cb) + (ca <= cb) + (ca > cb) + (ca >= cb) +
          (ca <=> cb) + ca.compare(cb) + (ur == ur) + (int)two.size() +
          (int)ir.size();
  auto nonConstEq = static_cast<bool (*)(folly::Range<const char *> &,
                                         folly::Range<const char *> &)>(
      &folly::operator==);
  r += nonConstEq(a, b);
  return r;
}

// 3. Escaped `fbvector` keeps `empty() == true` across `Range` view observers
//    (`compare`, const `==`/`<`, `size`) under `OPT`, while flag-off keeps the
//    `empty()` call (`OFF`).
// OPT-LABEL: cir.func {{.*}}@_Z23range_keeps_escaped_vecRKN5folly5RangeIPKcEES5_
// OPT-NOT: cir.call {{.*}}8fbvector{{.*}}5emptyEv
// OPT: cir.return
// OFF-LABEL: cir.func {{.*}}@_Z23range_keeps_escaped_vecRKN5folly5RangeIPKcEES5_
// OFF: cir.call {{.*}}8fbvector{{.*}}5emptyEv
// OFF: cir.return
bool range_keeps_escaped_vec(const folly::Range<const char *> &ca,
                             const folly::Range<const char *> &cb) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)(ca == cb);
  (void)(ca < cb);
  (void)ca.compare(cb);
  (void)ca.size();
  return v.empty();
}

// 4. Negative: non-const `operator==` and `Range<User *>::operator==` are
//    untagged and clobber escaped `v`.
// OPT-LABEL: cir.func {{.*}}@_Z24nonconst_eq_clobbers_vecRN5folly5RangeIPKcEES4_
// OPT: cir.call {{.*}}8fbvector{{.*}}5emptyEv
// OPT: cir.return
bool nonconst_eq_clobbers_vec(folly::Range<const char *> &a,
                              folly::Range<const char *> &b) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)(a == b);
  return v.empty();
}
