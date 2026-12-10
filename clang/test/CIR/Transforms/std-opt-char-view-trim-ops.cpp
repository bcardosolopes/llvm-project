// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `-cir-std-containers` tracks sequential single-block in-place trim
// and clear operations on audited local char views (`remove_prefix`,
// `remove_suffix`, `advance`, `subtract`, `uncheckedAdvance`,
// `uncheckedSubtract`, `pop_front`, `pop_back`, `clear`), including copies
// taken before/after a trim and `.spec.` specialization, while rejecting
// runtime amounts, OOB trims, conditional/loop trims, and functions with
// labels/gotos.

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
  void advance(std::size_t n);
  void subtract(std::size_t n);
  void uncheckedAdvance(std::size_t n) noexcept;
  void uncheckedSubtract(std::size_t n) noexcept;
  void pop_front() noexcept;
  void pop_back() noexcept;
  void clear() noexcept;
};
using StringPiece = Range<const char *>;
bool operator==(const StringPiece &a, const StringPiece &b) noexcept;
} // namespace folly

__attribute__((noinline)) static int spec_trimmed(std::string_view s) {
  return (int)s.size() + (s == std::string_view("v1", 2));
}

// 1. Positive: `remove_prefix` + `remove_suffix` + snapshot copy before trim +
//    `.spec.` specialization of trimmed view!
// ON-LABEL: cir.func dso_local @_Z14pos_sv_trim_okv
// ON-NOT: 4sizeEv
// ON-NOT: _ZSteq
// ON: cir.call @_ZL12spec_trimmedSt17basic_string_viewIcSt11char_traitsIcEE.spec.
// ON: cir.return
int pos_sv_trim_ok() {
  std::string_view sv("/api/v1/users", 13);
  std::string_view before = sv;
  sv.remove_prefix(5);
  sv.remove_suffix(6);
  return (int)before.size() + (int)sv.size() +
         (sv == std::string_view("v1", 2)) + spec_trimmed(sv);
}

// 2. Positive: `folly::StringPiece` `advance`/`subtract`/`pop_front`/
//    `pop_back`/`uncheckedAdvance`/`uncheckedSubtract`/`clear`!
// ON-LABEL: cir.func dso_local @_Z14pos_sp_trim_okv
// ON-NOT: 4sizeEv
// ON-NOT: 5emptyEv
// ON-NOT: _ZN5follyeq
// ON: cir.return
int pos_sp_trim_ok() {
  folly::StringPiece sp("/api/v1/users", 13);
  sp.advance(4);
  sp.pop_front();
  sp.subtract(5);
  sp.pop_back();
  int a = (int)sp.size() + (sp == folly::StringPiece("v1", 2));
  sp.uncheckedAdvance(1);
  sp.uncheckedSubtract(1);
  int b = sp.empty();
  folly::StringPiece sp2("abc", 3);
  sp2.clear();
  return a + b + sp2.empty();
}

// 3. Negative: OOB `advance(50)` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z14neg_oob_adv_spv
// ON: 4sizeEv
std::size_t neg_oob_adv_sp() {
  folly::StringPiece sp("/api/v1/users", 13);
  sp.advance(50);
  return sp.size();
}

// 4. Negative: conditional `if (cond) sv.remove_prefix(1)` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z13neg_cond_trimb
// ON: 4sizeEv
std::size_t neg_cond_trim(bool cond) {
  std::string_view sv("/api/v1/users", 13);
  if (cond)
    sv.remove_prefix(1);
  return sv.size();
}

// 5. Negative: loop-enclosed `remove_prefix(1)` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z13neg_loop_trimi
// ON: 4sizeEv
std::size_t neg_loop_trim(int n) {
  std::string_view sv("/api/v1/users", 13);
  for (int i = 0; i < n; ++i)
    sv.remove_prefix(1);
  return sv.size();
}

// OFF-NOT: .spec.
