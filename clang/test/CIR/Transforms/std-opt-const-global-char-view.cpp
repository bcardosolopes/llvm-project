// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `-cir-std-containers` resolves non-interposable `constant` global
// `std::basic_string_view<char>` (`{len, ptr}` and `{ptr, len}`) and
// `folly::Range<const char *>` (`{b_, e_}` and `#cir.zero`) views for direct
// query folds and caller-driven `.spec.` specialization (even inside loops),
// while rejecting mutable globals, weak globals, and views backed by mutable
// char arrays.

namespace std {
using size_t = __SIZE_TYPE__;
template <class T> struct char_traits {};
template <class CharT, class Traits = char_traits<CharT>>
class basic_string_view {
  size_t _M_len;
  const CharT *_M_str;

public:
  constexpr basic_string_view() noexcept : _M_len(0), _M_str(nullptr) {}
  constexpr basic_string_view(const CharT *s, size_t n) noexcept
      : _M_len(n), _M_str(s) {}
  size_t size() const noexcept;
  bool empty() const noexcept;
  const CharT &operator[](size_t i) const noexcept;
  size_t find(CharT c, size_t pos = 0) const noexcept;
};
using string_view = basic_string_view<char>;
bool operator==(string_view a, string_view b) noexcept;
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  constexpr Range() noexcept : b_(nullptr), e_(nullptr) {}
  constexpr Range(Iter b, Iter e) noexcept : b_(b), e_(e) {}
  constexpr Range(Iter b, std::size_t n) noexcept : b_(b), e_(b + n) {}
  std::size_t size() const noexcept;
  bool empty() const noexcept;
  bool startsWith(const Range &other) const noexcept;
};
using StringPiece = Range<const char *>;
bool operator==(const StringPiece &a, const StringPiece &b) noexcept;
} // namespace folly

static constexpr char kBuf[] = "/api/v1/users";
static constexpr std::string_view kSv(kBuf, 13);
static constexpr std::string_view kSvSub(kBuf + 5, 2);
static constexpr std::string_view kSvZero{};
static constexpr folly::StringPiece kSp(kBuf, 13);
static constexpr folly::StringPiece kSpSub(kBuf + 5, 2);
static constexpr folly::StringPiece kSpZero{};

static std::string_view gMutSv(kBuf, 13);
extern __attribute__((weak)) const std::string_view kWeakSv(kBuf, 13);
static char gMutBuf[] = "/api/v1/users";
static constexpr std::string_view kViewOfMutBuf(gMutBuf, 4);

// 1. Positive: direct queries on constant global `std::string_view` and
//    `folly::StringPiece` (full, offset sub-slice, and `#cir.zero` empty) fold!
// ON-LABEL: cir.func dso_local @_Z16pos_global_views
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: 4findEcm
// ON-NOT: 10startsWith
// ON-NOT: _ZSteq
// ON-NOT: _ZN5follyeq
// ON: cir.return
int pos_global_views() {
  return (int)kSv.size() + (int)kSvSub.size() + kSvZero.empty() +
         (int)kSv.find('/', 1) + (kSvSub == std::string_view("v1", 2)) +
         (int)kSp.size() + (int)kSpSub.size() + kSpZero.empty() +
         kSp.startsWith(folly::StringPiece("/api", 4)) +
         (kSpSub == folly::StringPiece("v1", 2));
}

// 2. Positive: `.spec.` specialization of `const View &` from constant globals
//    fires even inside a loop!
__attribute__((noinline)) static int spec_ref(const folly::StringPiece &sp,
                                              const folly::StringPiece &pfx) {
  return (int)sp.size() + sp.startsWith(pfx);
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL8spec_refRKN5folly5RangeIPKcEES5_.spec.
// ON-NOT: 4sizeEv
// ON-NOT: 10startsWith
// ON: cir.return
//
// ON-LABEL: cir.func dso_local @_Z18pos_global_spec_lpi
// ON: cir.call @_ZL8spec_refRKN5folly5RangeIPKcEES5_.spec.
int pos_global_spec_lp(int n) {
  int acc = 0;
  for (int i = 0; i < n; ++i)
    acc += spec_ref(kSp, kSpSub);
  return acc;
}

// 3. Negatives: mutable global, weak global, and `constexpr` view pointing into
//    a mutable char array MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z11neg_mut_sv_v
// ON: 4sizeEv
int neg_mut_sv_() { return (int)gMutSv.size(); }

// ON-LABEL: cir.func dso_local @_Z12neg_weak_sv_v
// ON: 4sizeEv
int neg_weak_sv_() { return (int)kWeakSv.size(); }

// ON-LABEL: cir.func dso_local @_Z15neg_mut_buf_sv_v
// ON: 4sizeEv
int neg_mut_buf_sv_() { return (int)kViewOfMutBuf.size(); }

// OFF-NOT: .spec.
