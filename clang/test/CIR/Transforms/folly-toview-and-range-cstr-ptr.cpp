// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-containers-stats -mllvm -cir-std-model-folly -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=folly,libstdc++ %s -o - 2>%t.stats | FileCheck %s --check-prefix=ON
// RUN: FileCheck %s --check-prefix=STATS < %t.stats
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `FollyModel.cpp` classifies:
// 1. `folly::basic_fbstring<char>::operator std::string_view() const` as
//    `StdMember::ToView` (preserving `fbstring` size/short-tier tracking while
//    still clearing contents under well-defined `const_cast<char *>` writes).
// 2. `folly::Range<const char *>::operator std::string_view() const` as
//    `StdMember::ToView` (`runsNoProgramCode = true`).
// 3. Free `folly::operator{==,<,<=,>,>=}` between `folly::StringPiece` and
//    `const char *` (matching `folly/Range.h`).

namespace std {
using size_t = __SIZE_TYPE__;
template <class T> struct char_traits {};
template <class T> struct allocator {};
template <class CharT, class Traits = char_traits<CharT>>
class basic_string_view {
  size_t _M_len;
  const CharT *_M_str;

public:
  constexpr basic_string_view() noexcept : _M_len(0), _M_str(nullptr) {}
  constexpr basic_string_view(const CharT *s, size_t n) noexcept
      : _M_len(n), _M_str(s) {}
  size_t size() const noexcept;
  const CharT *data() const noexcept;
};
using string_view = basic_string_view<char>;
} // namespace std

namespace folly {
template <class Char> class fbstring_core {
  char buf_[24];
};
template <class E, class T = std::char_traits<E>, class A = std::allocator<E>,
          class Storage = fbstring_core<E>>
class basic_fbstring {
  Storage store_;

public:
  basic_fbstring(const E *s) noexcept;
  ~basic_fbstring() noexcept;
  std::size_t size() const noexcept;
  operator std::basic_string_view<E, T>() const noexcept;
};
using fbstring = basic_fbstring<char>;
bool operator==(const fbstring &a, const char *b);

template <class Iter> class Range {
  Iter b_, e_;

public:
  Range(const char *s) noexcept;
  std::size_t size() const noexcept;
  operator std::string_view() const noexcept;
};
using StringPiece = Range<const char *>;

bool operator==(const StringPiece &a, const char *b) noexcept;
bool operator<(const StringPiece &a, const char *b) noexcept;
bool operator==(const char *a, const StringPiece &b) noexcept;
} // namespace folly

// 1. Positive: `fbstring::operator std::string_view()` preserves `s.size()`
//    folding (-> 5), while `const_cast<char *>(sv.data())[0] = 'X'` blocks
//    `s == "hello"` folding (well-defined C++).
// ON-LABEL: cir.func dso_local @_Z19pos_fbstring_toviewv
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<5>
// ON: _ZN5follyeqERKNS_14basic_fbstring
int pos_fbstring_toview() {
  folly::fbstring s("hello");
  std::string_view sv = s;
  const_cast<char *>(sv.data())[0] = 'X';
  bool eq = (s == "hello");
  return (int)s.size() + (eq ? 10 : 0);
}

// 2. Positive: `StringPiece::operator std::string_view()` + `const char *`
//    free relational operators (`sp == p`, `sp < p`, `p == sp`) fold cleanly.
// ON-LABEL: cir.func dso_local @_Z25pos_range_toview_cstr_ptrv
// ON-NOT: _ZN5follyeq
// ON-NOT: _ZN5follylt
// ON: cir.return
int pos_range_toview_cstr_ptr() {
  folly::StringPiece sp("alpha");
  std::string_view sv = sp;
  return (int)sv.size() + (sp == static_cast<const char *>("alpha")) +
         (sp < static_cast<const char *>("beta")) +
         (static_cast<const char *>("alpha") == sp);
}

// STATS: "raised.folly.fbstring.to_view":1
// STATS: "raised.folly.range.equal_cstr_str":1
// STATS: "raised.folly.range.equal_str_cstr":1
// STATS: "raised.folly.range.less_str_cstr":1
// STATS: "raised.folly.range.to_view":1
// OFF-NOT: cir.const #cir.int<5>
