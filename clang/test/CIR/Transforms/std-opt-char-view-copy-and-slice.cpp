// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `-cir-std-containers` propagates literal char-view facts across:
//   - local copies (`cir.copy` / load+store) from local or constant global views
//   - in-bounds constant `substr` / `subpiece` / `uncheckedSubpiece` slices
//     (including chained slices, `pos == size()` empty tail, and `.spec.` calls)
// while rejecting OOB `substr` (`pos > size()`), mutated parent/copy views,
// and non-constant `pos`/`len`.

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
  Range subpiece(std::size_t first, std::size_t len = npos) const;
  Range uncheckedSubpiece(std::size_t first, std::size_t len = npos) const;
  void advance(std::size_t n);
};
using StringPiece = Range<const char *>;
bool operator==(const StringPiece &a, const StringPiece &b) noexcept;
} // namespace folly

static constexpr char kUrlBuf[] = "/api/v1/users";
static constexpr std::string_view kUrl(kUrlBuf, 13);

__attribute__((noinline)) static int spec_slice(std::string_view s) {
  return (int)s.size() + (s == std::string_view("v1", 2));
}

// 1. Positive: copy from local & global view, chained `substr`, `subpiece`,
//    `uncheckedSubpiece`, `pos == size()` empty tail, and `.spec.` on slice!
// ON-LABEL: cir.func dso_local @_Z16pos_copy_and_subv
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: _ZSteq
// ON-NOT: _ZN5follyeq
// ON: cir.call @_ZL10spec_sliceSt17basic_string_viewIcSt11char_traitsIcEE.spec.
// ON: cir.return
int pos_copy_and_sub() {
  std::string_view s = kUrl;
  std::string_view c = s;
  auto tail = c.substr(1);
  auto ver = tail.substr(4, 2);
  auto emptyTail = c.substr(13);
  folly::StringPiece sp("/api/v1/users", 13);
  folly::StringPiece spCopy = sp;
  auto spVer = spCopy.subpiece(5, 2);
  auto spU = spCopy.uncheckedSubpiece(8, 5);
  return (int)c.size() + (int)ver.size() + (ver == std::string_view("v1", 2)) +
         emptyTail.empty() + (int)spVer.size() +
         (spVer == folly::StringPiece("v1", 2)) + (int)spU.size() +
         spec_slice(ver);
}

// 2. Negative: OOB `substr(20, 2)` throws `std::out_of_range` -> MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z11neg_oob_subv
// ON: 4sizeEv
std::size_t neg_oob_sub() {
  auto bad = kUrl.substr(20, 2);
  return bad.size();
}

// 3. Negative: runtime-mutated copy or runtime-mutated parent MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z12neg_mut_copym
// ON: 4sizeEv
std::size_t neg_mut_copy(std::size_t k) {
  std::string_view c = kUrl;
  c.remove_prefix(k);
  return c.size();
}

// ON-LABEL: cir.func dso_local @_Z14neg_mut_parentm
// ON: 4sizeEv
std::size_t neg_mut_parent(std::size_t k) {
  folly::StringPiece sp("/api/v1/users", 13);
  sp.advance(k);
  auto sub = sp.subpiece(5, 2);
  return sub.size();
}

// OFF-NOT: .spec.
