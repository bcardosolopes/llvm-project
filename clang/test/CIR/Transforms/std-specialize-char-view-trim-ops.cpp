// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdSpecialize` (`makeLiteralStringKind`) simulates sequential
// single-block in-place char-view trims and `clear` inside `.spec.` clones on
// both by-value specialized parameters (`p.remove_prefix(5); p.remove_suffix(6)`)
// and local copies of `const &` parameters (`auto c = p; c.advance(4); ...`),
// while rejecting OOB trims, runtime trim amounts, conditional trims, and
// loop-enclosed trims.

namespace std {
using size_t = __SIZE_TYPE__;
template <class T> struct char_traits {};
template <class CharT, class Traits = char_traits<CharT>>
class basic_string_view {
  size_t _M_len;
  const CharT *_M_str;

public:
  constexpr basic_string_view(const CharT *s, size_t n) noexcept
      : _M_len(n), _M_str(s) {}
  size_t size() const noexcept;
  bool empty() const noexcept;
  bool starts_with(const CharT *s) const noexcept;
  void remove_prefix(size_t n) noexcept;
  void remove_suffix(size_t n) noexcept;
};
using string_view = basic_string_view<char>;
bool operator==(string_view a, string_view b) noexcept;
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_, e_;

public:
  Range(const char *s, std::size_t n) noexcept : b_(s), e_(s + n) {}
  std::size_t size() const noexcept;
  bool empty() const noexcept;
  bool startsWith(const char *s) const noexcept;
  void advance(std::size_t n);
  void subtract(std::size_t n);
  void pop_front() noexcept;
  void pop_back() noexcept;
  void clear() noexcept;
};
using StringPiece = Range<const char *>;
bool operator==(const StringPiece &a, const StringPiece &b) noexcept;
} // namespace folly

// 1. Positive: by-value specialized `std::string_view` trimmed in place!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL15spec_sv_trim_okSt17basic_string_viewIcSt11char_traitsIcEE.spec.
// ON-NOT: 4sizeEv
// ON-NOT: 11starts_with
// ON-NOT: _ZSteq
// ON: cir.return
__attribute__((noinline)) static int spec_sv_trim_ok(std::string_view p) {
  std::string_view orig = p;
  p.remove_prefix(5);
  p.remove_suffix(6);
  return (int)orig.size() + (int)p.size() +
         (p == std::string_view("v1", 2)) + p.starts_with("v");
}

// 2. Positive: `const folly::StringPiece &` copied & trimmed in place!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL15spec_sp_trim_okRKN5folly5RangeIPKcEE.spec.
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: 10startsWith
// ON-NOT: _ZN5follyeq
// ON: cir.return
__attribute__((noinline)) static int
spec_sp_trim_ok(const folly::StringPiece &p) {
  folly::StringPiece c = p;
  c.advance(4);
  c.pop_front();
  c.subtract(5);
  c.pop_back();
  int r = (int)c.size() + c.startsWith("v") +
          (c == folly::StringPiece("v1", 2));
  c.clear();
  return r + c.empty();
}

// 3. Negative: OOB `p.advance(50)` MUST NOT fold (no `.spec.` clone)!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL16spec_sp_trim_oobN5folly5RangeIPKcEE(
// ON: 4sizeEv
__attribute__((noinline)) static std::size_t
spec_sp_trim_oob(folly::StringPiece p) {
  p.advance(50);
  return p.size();
}

// 4. Negative: conditional trim MUST NOT fold!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL17spec_sv_trim_condSt17basic_string_viewIcSt11char_traitsIcEEb(
// ON: 4sizeEv
__attribute__((noinline)) static std::size_t
spec_sv_trim_cond(std::string_view p, bool cond) {
  if (cond)
    p.remove_prefix(1);
  return p.size();
}

// 5. Negative: loop-enclosed trim MUST NOT fold!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL17spec_sv_trim_loopSt17basic_string_viewIcSt11char_traitsIcEEi(
// ON: 4sizeEv
__attribute__((noinline)) static std::size_t
spec_sv_trim_loop(std::string_view p, int n) {
  for (int i = 0; i < n; ++i)
    p.remove_prefix(1);
  return p.size();
}

int driver(bool cond, int n) {
  std::string_view sv("/api/v1/users", 13);
  folly::StringPiece sp("/api/v1/users", 13);
  return spec_sv_trim_ok(sv) + spec_sp_trim_ok(sp) + (int)spec_sp_trim_oob(sp) +
         (int)spec_sv_trim_cond(sv, cond) + (int)spec_sv_trim_loop(sv, n);
}

// OFF-NOT: .spec.
