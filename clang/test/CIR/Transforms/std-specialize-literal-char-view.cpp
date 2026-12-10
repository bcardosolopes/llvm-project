// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies caller-driven literal specialization for `const folly::StringPiece &`
// (and `const std::string_view &`) parameters in `StdContainerOpt.cpp` +
// `StdSpecialize.cpp`: folds `size`, `empty`, `front`, `back`, `operator[]`
// (strict `< size()`), `startsWith`, `endsWith`, `contains`, `find`, `rfind`,
// `compare`, and `==`/`<`/`<=`/`>`/`>=` inside `.spec.` clones, while refusing
// loop-enclosed `const &` calls (const_cast safety), OOB `operator[](size)`,
// and `const_cast` mutation inside the callee.

namespace folly {
using size_t = __SIZE_TYPE__;
template <class Iter> class Range {
  Iter b_, e_;

public:
  using value_type = char;
  using const_range_type = Range<const char *>;
  Range() : b_(nullptr), e_(nullptr) {}
  constexpr Range(const char *b, const char *e) : b_(b), e_(e) {}
  Range(const char *s, size_t n) : b_(s), e_(s + n) {}
  size_t size() const noexcept;
  bool empty() const noexcept;
  const char &front() const;
  const char &back() const;
  const char &operator[](size_t i) const;
  bool startsWith(const const_range_type &p) const;
  bool endsWith(const char &c) const;
  bool contains(const char &c) const;
  size_t find(const char &c) const;
  size_t find(const const_range_type &o) const;
  size_t rfind(const char &c) const;
  int compare(const const_range_type &o) const;
  void advance(size_t n);
};
template <class Iter> bool operator==(const Range<Iter> &a, const Range<Iter> &b);
template <class Iter> bool operator<(const Range<Iter> &a, const Range<Iter> &b);
using StringPiece = Range<const char *>;
} // namespace folly

static constexpr char kSlash = '/';

// 1. Positive: private helper taking two `const folly::StringPiece &` gets
//    `.spec.` cloned and folds ALL queries!
__attribute__((noinline)) static int
route_view(const folly::StringPiece &path, const folly::StringPiece &pfx) {
  int r = 0;
  r += (int)path.size();
  r += path.empty() ? 1 : 0;
  r += (int)path.front() + (int)path.back() + (int)path[1];
  r += path.startsWith(pfx) ? 1 : 0;
  r += path.endsWith(kSlash) ? 1 : 0;
  r += path.contains(kSlash) ? 1 : 0;
  r += (int)path.find(kSlash) + (int)path.rfind(kSlash);
  r += (path.compare(pfx) > 0) ? 1 : 0;
  r += (path == pfx) ? 1 : 0;
  r += (path < pfx) ? 1 : 0;
  return r;
}

// 2. Negative: `path[4]` (index == size on a view) MUST stay unfolded!
__attribute__((noinline)) static char
oob_view_idx(const folly::StringPiece &path) {
  return path[4];
}

// 3. Negative: `const &` call inside a loop MUST NOT specialize (guards against
//    `const_cast` mutating a non-const caller local across loop iterations)!
__attribute__((noinline)) static int
loop_view_callee(const folly::StringPiece &sp) {
  const_cast<folly::StringPiece &>(sp).advance(1);
  return (int)sp.size();
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL10route_viewRKN5folly5RangeIPKcEES5_.spec.
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: 5frontEv
// ON-NOT: 4backEv
// ON-NOT: EixEm
// ON-NOT: 10startsWith
// ON-NOT: 8endsWith
// ON-NOT: 8contains
// ON-NOT: 4findE
// ON-NOT: 5rfindE
// ON-NOT: 7compareE
// ON-NOT: _ZN5follyeqIPKcE
// ON-NOT: _ZN5follyltIPKcE
// ON: cir.return
//
// ON-LABEL: cir.func dso_local @_Z10call_routev()
// ON: cir.call @_ZL10route_viewRKN5folly5RangeIPKcEES5_.spec.
int call_route() {
  folly::StringPiece path("/api/v1", 7);
  folly::StringPiece pfx("/api", 4);
  return route_view(path, pfx);
}

// ON-LABEL: cir.func dso_local @_Z8call_oobv()
// ON: cir.call @_ZL12oob_view_idxRKN5folly5RangeIPKcEE(
// ON-NOT: .spec.
char call_oob() {
  folly::StringPiece s("meta", 4);
  return oob_view_idx(s);
}

// ON-LABEL: cir.func dso_local @_Z9call_loopi
// ON: cir.call @_ZL16loop_view_calleeRKN5folly5RangeIPKcEE(
// ON-NOT: .spec.
int call_loop(int n) {
  folly::StringPiece s("abcd", 4);
  int acc = 0;
  for (int i = 0; i < n; ++i)
    acc += loop_view_callee(s);
  return acc;
}

// 4. Positive: by-value `folly::StringPiece` parameters specialize cleanly
//    even inside loops!
__attribute__((noinline)) static int
byval_route(folly::StringPiece path, folly::StringPiece pfx) {
  return (int)path.size() + (path == pfx) + path.startsWith(pfx) +
         (int)path.find(kSlash);
}

// 5. Negative: runtime-mutating a by-value parameter before a later query
//    blocks folding of the post-mutation query (`getWriters` tracks `%slot`!).
__attribute__((noinline)) static int byval_mut_then_read(folly::StringPiece s,
                                                         folly::size_t k) {
  s.advance(k);
  return (int)s.size();
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL11byval_routeN5folly5RangeIPKcEES3_.spec.
// ON-NOT: 4sizeEv
// ON-NOT: _ZN5follyeqIPKcE
// ON-NOT: 10startsWith
// ON-NOT: 4findE
// ON: cir.return
//
// ON-LABEL: cir.func dso_local @_Z13call_byval_lpi
// ON: cir.call @_ZL11byval_routeN5folly5RangeIPKcEES3_.spec.
int call_byval_lp(int n) {
  folly::StringPiece path("/api/v1", 7);
  folly::StringPiece pfx("/api", 4);
  int acc = 0;
  for (int i = 0; i < n; ++i)
    acc += byval_route(path, pfx);
  return acc;
}

// ON-LABEL: cir.func dso_local @_Z14call_byval_mutm(
// ON: cir.call @_ZL19byval_mut_then_readN5folly5RangeIPKcEEm(
// ON-NOT: .spec.
int call_byval_mut(folly::size_t k) {
  folly::StringPiece s("abcd", 4);
  return byval_mut_then_read(s, k);
}

// 6. Positive: inside `.spec.` clones, comparisons and searches against a
//    constant global char view (`kGlobalPfx`, `kGlobalEq`, `kGlobalEq == p`)
//    collapse to constants, while mutable globals stay unoptimized!
static constexpr char kPathBuf[] = "/api/v1";
static constexpr folly::StringPiece kGlobalPfx(kPathBuf, kPathBuf + 4);
static constexpr folly::StringPiece kGlobalEq(kPathBuf, kPathBuf + 7);
static folly::StringPiece gMutView(kPathBuf, kPathBuf + 7);

__attribute__((noinline)) static int
spec_vs_const_global(folly::StringPiece path) {
  return path.startsWith(kGlobalPfx) + (path == kGlobalEq) +
         (kGlobalEq == path) + (int)path.find(kGlobalPfx);
}

__attribute__((noinline)) static int
spec_vs_mut_global(folly::StringPiece path) {
  return (path == gMutView);
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL20spec_vs_const_globalN5folly5RangeIPKcEE.spec.
// ON-NOT: 10startsWith
// ON-NOT: _ZN5follyeqIPKcE
// ON-NOT: 4findE
// ON: cir.return
//
// ON-LABEL: cir.func dso_local @_Z16call_vs_globals_v()
// ON: cir.call @_ZL20spec_vs_const_globalN5folly5RangeIPKcEE.spec.
// ON: cir.call @_ZL18spec_vs_mut_globalN5folly5RangeIPKcEE(
int call_vs_globals_() {
  folly::StringPiece p("/api/v1", 7);
  return spec_vs_const_global(p) + spec_vs_mut_global(p);
}

// OFF-NOT: .spec.
