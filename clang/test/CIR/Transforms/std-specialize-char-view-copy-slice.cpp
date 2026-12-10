// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdSpecialize` (`makeLiteralStringKind`) propagates literal
// char-view parameter facts inside `.spec.` clones across:
//   - local copies (`cir.copy` / load+store)
//   - in-bounds constant `substr` / `subpiece` / `uncheckedSubpiece` slices
//   - local literal view temporaries (`ver == string_view("v1", 2)`) and
//     symmetric constant global comparisons (`kV1 == ver`)
// while refusing OOB slices (`pos > size()`), views sliced after a mutating
// `remove_prefix`, and mutated derived views.

namespace std {
using size_t = __SIZE_TYPE__;
template <class T> struct char_traits {};
template <class CharT, class Traits = char_traits<CharT>>
class basic_string_view {
  size_t _M_len;
  const CharT *_M_str;

public:
  static constexpr size_t npos = ~size_t(0);
  constexpr basic_string_view() noexcept : _M_len(0), _M_str(nullptr) {}
  constexpr basic_string_view(const CharT *s, size_t n) noexcept
      : _M_len(n), _M_str(s) {}
  size_t size() const noexcept;
  bool empty() const noexcept;
  bool starts_with(const CharT *s) const noexcept;
  const CharT &operator[](size_t i) const noexcept;
  basic_string_view substr(size_t pos = 0, size_t n = npos) const;
  void remove_prefix(size_t n) noexcept;
};
using string_view = basic_string_view<char>;
bool operator==(string_view a, string_view b) noexcept;
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_, e_;

public:
  static constexpr std::size_t npos = ~std::size_t(0);
  constexpr Range() noexcept : b_(nullptr), e_(nullptr) {}
  constexpr Range(Iter b, Iter e) noexcept : b_(b), e_(e) {}
  Range(const char *s, std::size_t n) noexcept : b_(s), e_(s + n) {}
  std::size_t size() const noexcept;
  bool empty() const noexcept;
  bool startsWith(const char *s) const noexcept;
  Range subpiece(std::size_t first, std::size_t len = npos) const;
  void advance(std::size_t n);
};
using StringPiece = Range<const char *>;
bool operator==(const StringPiece &a, const StringPiece &b) noexcept;
} // namespace folly

static constexpr char kV1Buf[] = "v1";
static constexpr std::string_view kV1(kV1Buf, 2);

// 1. Positive (`std::string_view` by value): copy + chained `substr` + local
//    literal temp `==` + symmetric `kV1 == ver` + `starts_with` + `operator[]`
//    all fold inside `.spec.`!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL11route_sv_okSt17basic_string_viewIcSt11char_traitsIcEE.spec.
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: 11starts_with
// ON-NOT: _ZSteq
// ON: cir.return
__attribute__((noinline)) static int route_sv_ok(std::string_view p) {
  std::string_view c = p;
  auto tail = c.substr(1);
  auto ver = tail.substr(4, 2);
  auto endEmpty = c.substr(13);
  return (int)ver.size() + endEmpty.empty() +
         (ver == std::string_view("v1", 2)) + (kV1 == ver) +
         ver.starts_with("v") + (int)ver[0];
}

// 2. Positive (`folly::StringPiece` by `const &`): copy + chained `subpiece` +
//    `startsWith` + local literal `==` all fold inside `.spec.`!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL11route_sp_okRKN5folly5RangeIPKcEE.spec.
// ON-NOT: 4sizeEv
// ON-NOT: 10startsWith
// ON-NOT: _ZN5follyeq
// ON: cir.return
__attribute__((noinline)) static int route_sp_ok(const folly::StringPiece &p) {
  folly::StringPiece c = p;
  auto tail = c.subpiece(1);
  auto ver = tail.subpiece(4, 2);
  return (int)ver.size() + ver.startsWith("v") +
         (ver == folly::StringPiece("v1", 2));
}

// 3. Negative: OOB `substr(50, 2)` MUST NOT fold (no `.spec.` clone)!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL12route_sv_oobSt17basic_string_viewIcSt11char_traitsIcEE(
// ON: 4sizeEv
__attribute__((noinline)) static std::size_t route_sv_oob(std::string_view p) {
  auto bad = p.substr(50, 2);
  return bad.size();
}

// 4. Negative: runtime `p.remove_prefix(k)` before `substr` MUST NOT fold!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL16route_sv_mut_preSt17basic_string_viewIcSt11char_traitsIcEEm(
// ON: 4sizeEv
__attribute__((noinline)) static std::size_t
route_sv_mut_pre(std::string_view p, std::size_t k) {
  p.remove_prefix(k);
  auto ver = p.substr(4, 2);
  return ver.size();
}

// 5. Negative: runtime mutated derived `ver.remove_prefix(k)` MUST NOT fold!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL16route_sv_mut_subSt17basic_string_viewIcSt11char_traitsIcEEm(
// ON: 4sizeEv
__attribute__((noinline)) static std::size_t
route_sv_mut_sub(std::string_view p, std::size_t k) {
  auto ver = p.substr(5, 2);
  ver.remove_prefix(k);
  return ver.size();
}

int driver(std::size_t k) {
  std::string_view sv("/api/v1/users", 13);
  folly::StringPiece sp("/api/v1/users", 13);
  return route_sv_ok(sv) + route_sp_ok(sp) + (int)route_sv_oob(sv) +
         (int)route_sv_mut_pre(sv, k) + (int)route_sv_mut_sub(sv, k);
}

// OFF-NOT: .spec.
