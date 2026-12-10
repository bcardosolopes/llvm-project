// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `-cir-std-containers` resolves audited char views constructed from
// immutable, unescaped local `std::string` (`operator std::string_view()`) or
// `folly::Range(const std::string &)` (including subsequent trims), while
// blocking contents folding whenever well-defined `const_cast<char *>` writes
// through `sv.data()`, `s.data()`, or a second view borrow are possible, and
// rejecting mutated strings, escaped strings, and dangling views.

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
  void remove_prefix(size_t n) noexcept;
};
using string_view = basic_string_view<char>;
bool operator==(string_view a, string_view b) noexcept;

inline namespace __cxx11 {
template <class CharT, class Traits = char_traits<CharT>,
          class Alloc = allocator<CharT>>
class basic_string {
  struct _Alloc_hider : Alloc {
    CharT *_M_p;
  } _M_dataplus;
  size_t _M_string_length;
  enum { _S_local_capacity = 15 / sizeof(CharT) };
  union {
    CharT _M_local_buf[_S_local_capacity + 1];
    size_t _M_allocated_capacity;
  };

public:
  basic_string() noexcept;
  basic_string(const CharT *s, const Alloc &a = Alloc()) noexcept;
  ~basic_string() noexcept;
  void reserve();
  operator basic_string_view<CharT, Traits>() const noexcept;
  CharT &operator[](size_t i) noexcept;
  const CharT *data() const noexcept;
  void push_back(CharT c);
};
using string = basic_string<char>;
} // namespace __cxx11
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_, e_;

public:
  Range(const std::string &s) noexcept;
  std::size_t size() const noexcept;
};
using StringPiece = Range<const char *>;
} // namespace folly

extern void escape_str(std::string &);

// 1. Positive: `std::string` -> `string_view` (`ToView`) + trim folds BOTH
//    `size()` (-> 8) and `sv == "v1/users"` (-> true)!
// ON-LABEL: cir.func dso_local @_Z16pos_sv_from_str_v
// ON-NOT: 4sizeEv
// ON-NOT: _ZSteq
// ON: cir.const #cir.int<8>
// ON: cir.const #true
// ON: cir.return
int pos_sv_from_str_() {
  std::string s("/api/v1/users");
  std::string_view sv = s;
  sv.remove_prefix(5);
  return (int)sv.size() + (sv == std::string_view("v1/users", 8));
}

// 2. Positive: `folly::StringPiece(const std::string &)` folds `sp.size()` -> 13!
// ON-LABEL: cir.func dso_local @_Z16pos_sp_from_str_v
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<13>
// ON: cir.return
std::size_t pos_sp_from_str_() {
  std::string s("/api/v1/users");
  folly::StringPiece sp(s);
  return sp.size();
}

// 3. Adversarial negative: `const_cast<char *>(sv.data())[0] = 'X'` is
//    well-defined on non-const `std::string` -> `sv ==` MUST NOT fold, while
//    `sv.size()` still safely folds to 13!
// ON-LABEL: cir.func dso_local @_Z22neg_const_cast_sv_datav
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<13>
// ON: _ZSteq
int neg_const_cast_sv_data() {
  std::string s("/api/v1/users");
  std::string_view sv = s;
  const_cast<char *>(sv.data())[0] = 'X';
  return (int)sv.size() + (sv == std::string_view("/api/v1/users", 13));
}

// 4. Adversarial negative: `const_cast<char *>(s.data())[0] = 'X'` via `s`
//    (or a second `ToView` borrow) MUST block `sv ==` contents folding!
// ON-LABEL: cir.func dso_local @_Z21neg_const_cast_s_datav
// ON: _ZSteq
bool neg_const_cast_s_data() {
  std::string s("/api/v1/users");
  std::string_view sv = s;
  const_cast<char *>(s.data())[0] = 'X';
  return sv == std::string_view("/api/v1/users", 13);
}

// 5. Adversarial negative: second `ToView` borrow `sv2` -> MUST block `sv ==`!
// ON-LABEL: cir.func dso_local @_Z17neg_second_borrowv
// ON: _ZSteq
bool neg_second_borrow() {
  std::string s("/api/v1/users");
  std::string_view sv = s;
  std::string_view sv2 = s;
  const_cast<char *>(sv2.data())[0] = 'X';
  return sv == std::string_view("/api/v1/users", 13);
}

// 6. Negative: non-`const` `s[0] = 'X'` mutates buffer -> MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z16neg_mut_str_elemv
// ON: _ZSteq
bool neg_mut_str_elem() {
  std::string s("/api/v1/users");
  std::string_view sv = s;
  s[0] = 'X';
  return sv == std::string_view("/api/v1/users", 13);
}

// 7. Negative: `s.push_back('!')` mutates string -> MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z16neg_mut_str_pushv
// ON: 4sizeEv
std::size_t neg_mut_str_push() {
  std::string s("/api/v1/users");
  std::string_view sv = s;
  s.push_back('!');
  return sv.size();
}

// 8. Negative: escaped string -> MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z15neg_escaped_strv
// ON: 4sizeEv
std::size_t neg_escaped_str() {
  std::string s("/api/v1/users");
  escape_str(s);
  std::string_view sv = s;
  return sv.size();
}

// 9. Negative: dangling view outliving inner-scope `std::string` -> MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z16neg_dangling_strv
// ON: 4sizeEv
std::size_t neg_dangling_str() {
  std::string_view sv;
  {
    std::string s("/api/v1/users");
    sv = s;
  }
  return sv.size();
}

// OFF-LABEL: cir.func dso_local @_Z16pos_sv_from_str_v
// OFF: 4sizeEv
