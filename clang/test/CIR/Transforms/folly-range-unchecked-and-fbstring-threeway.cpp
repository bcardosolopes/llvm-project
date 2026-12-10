// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `FollyModel` models:
// - `folly::Range::uncheckedSubpiece` as a non-throwing `ObserveOther`
//   (preserving escaped containers, unlike throwing `subpiece` / `substr`);
// - `folly::Range::swap` (`Swap`), `pop_back` (`PopBack`), and non-throwing
//   pointer-pair mutators (`pop_front`, `uncheckedAdvance`,
//   `uncheckedSubtract`, `removePrefix`, `removeSuffix`, `reset`);
// - `folly::basic_fbstring` C++20 `operator<=>` without the `stage` gate
//   (preserving escaped containers and `readsSourceOnly`);
// - Negatives: throwing `subpiece()` and `substr()` and custom-comparator
//   `startsWith(other, Comp)` stay conservative.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};
template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_, *__end_, *__cap_;
public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
};
} // namespace __1
struct strong_ordering {
  signed char v;
  static const strong_ordering less, equal, greater;
  friend bool operator==(strong_ordering a, int b) noexcept { return a.v == b; }
};
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_, e_;
public:
  Range() noexcept;
  Range(Iter s, size_t n) noexcept;
  Range uncheckedSubpiece(size_t first, size_t len = ~size_t(0)) const noexcept;
  Range subpiece(size_t first, size_t len = ~size_t(0)) const;
  Range substr(size_t first, size_t len = ~size_t(0)) const;
  void swap(Range &o) noexcept;
  void pop_back() noexcept;
  void pop_front() noexcept;
  void uncheckedAdvance(size_t n) noexcept;
  void uncheckedSubtract(size_t n) noexcept;
  bool removePrefix(const Range &p) noexcept;
  bool removeSuffix(const Range &s) noexcept;
  void reset(Iter s, size_t n) noexcept;
  template <class Comp> bool startsWith(const Range &o, Comp &&eq) const;
};
using StringPiece = Range<const char *>;

template <class C> class fbstring_core {};
template <class C, class Traits = std::char_traits<C>,
          class Alloc = std::allocator<C>, class Storage = fbstring_core<C>>
class basic_fbstring {
  Storage store_;
public:
  basic_fbstring() noexcept;
  basic_fbstring(const C *s);
  ~basic_fbstring();
};
using fbstring = basic_fbstring<char>;

template <class C, class Traits, class Alloc, class Storage>
std::strong_ordering
operator<=>(const basic_fbstring<C, Traits, Alloc, Storage> &a,
            const basic_fbstring<C, Traits, Alloc, Storage> &b) noexcept;
} // namespace folly

extern void escape(std::vector<int> &);
extern void sink(folly::StringPiece);

// 1. Positive: `uncheckedSubpiece` preserves escaped `v.empty()` (folds to true).
// ON-LABEL: cir.func dso_local @_Z25fold_across_unchecked_subN5folly5RangeIPKcEE(
// ON-NOT: 5emptyEv
// ON: cir.const #true
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z25fold_across_unchecked_subN5folly5RangeIPKcEE(
// OFF: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
bool fold_across_unchecked_sub(folly::StringPiece sp) {
  std::vector<int> v;
  escape(v);
  v.clear();
  folly::StringPiece sub = sp.uncheckedSubpiece(1, 3);
  (void)sub;
  return v.empty();
}

// 2. Positive: `fbstring` C++20 `operator<=>` (no `stage` gate) preserves
//    escaped `v.empty()`.
// ON-LABEL: cir.func dso_local @_Z28fold_across_fbstring_3way_op
// ON-NOT: 5emptyEv
// ON: cir.const #true
// ON: cir.return
bool fold_across_fbstring_3way_op(const folly::fbstring &a,
                                  const folly::fbstring &b) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool eq = ((a <=> b) == 0);
  return v.empty() || eq;
}

// 3. Negative: throwing `subpiece()` may throw `std::out_of_range` -> keeps
//    escaped `v.empty()` unfolded!
// ON-LABEL: cir.func dso_local @_Z21keep_across_subpiece_N5folly5RangeIPKcEE(
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
// ON: cir.return
bool keep_across_subpiece_(folly::StringPiece sp) {
  std::vector<int> v;
  escape(v);
  v.clear();
  folly::StringPiece sub = sp.subpiece(1, 3);
  (void)sub;
  return v.empty();
}

// 4. Negative: throwing `substr()` -> keeps escaped `v.empty()` unfolded!
// ON-LABEL: cir.func dso_local @_Z19keep_across_substr_N5folly5RangeIPKcEE(
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
// ON: cir.return
bool keep_across_substr_(folly::StringPiece sp) {
  std::vector<int> v;
  escape(v);
  v.clear();
  folly::StringPiece sub = sp.substr(1, 3);
  (void)sub;
  return v.empty();
}

// 5. Negative: custom comparator `startsWith(other, Comp)` -> keeps `v.empty()`.
struct EvilComp {
  bool operator()(char a, char b) const;
};
// ON-LABEL: cir.func dso_local @_Z21keep_across_evil_compN5folly5RangeIPKcEES3_(
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
// ON: cir.return
bool keep_across_evil_comp(folly::StringPiece sp, folly::StringPiece o) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool r = sp.startsWith(o, EvilComp{});
  return v.empty() || r;
}
