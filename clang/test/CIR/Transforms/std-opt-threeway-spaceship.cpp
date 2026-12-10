// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `-cir-std-containers` folds C++20 `operator<=>` returning
// `std::strong_ordering` (`ThreeWayViewView`, `ThreeWayStrStr`,
// `ThreeWayStrCStr`, `ThreeWayCStrStr`) to ABI-exact `#cir.const_record`
// constants read from Clang's AST (`less`, `equal`, `greater`), including
// high-bit byte ordering (`0x80 > 0x7f`) and empty/non-empty size-interval
// cases, while keeping unknown runtime comparisons unfolded.

namespace std {
using size_t = __SIZE_TYPE__;
class strong_ordering {
  signed char _M_value;
  constexpr explicit strong_ordering(signed char v) noexcept : _M_value(v) {}

public:
  static const strong_ordering less;
  static const strong_ordering equal;
  static const strong_ordering greater;
  friend constexpr bool operator<(strong_ordering v, int) noexcept {
    return v._M_value < 0;
  }
  friend constexpr bool operator==(strong_ordering v, int) noexcept {
    return v._M_value == 0;
  }
  friend constexpr bool operator>(strong_ordering v, int) noexcept {
    return v._M_value > 0;
  }
};
inline constexpr strong_ordering strong_ordering::less(-1);
inline constexpr strong_ordering strong_ordering::equal(0);
inline constexpr strong_ordering strong_ordering::greater(1);

template <class T> struct char_traits {};
template <class T> struct allocator {};
template <class CharT, class Traits = char_traits<CharT>>
class basic_string_view {
  size_t _M_len;
  const CharT *_M_str;

public:
  constexpr basic_string_view(const CharT *s, size_t n) noexcept
      : _M_len(n), _M_str(s) {}
};
using string_view = basic_string_view<char>;
strong_ordering operator<=>(string_view a, string_view b) noexcept;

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
  basic_string(const CharT *s, const Alloc &a = Alloc());
  ~basic_string();
  void reserve();
  void push_back(CharT c);
};
using string = basic_string<char>;
} // namespace __cxx11
using __cxx11::string;
strong_ordering operator<=>(const string &a, const string &b) noexcept;
strong_ordering operator<=>(const string &a, const char *b) noexcept;
strong_ordering operator<=>(const char *a, const string &b) noexcept;
} // namespace std

// 1. Positive: `string_view` `<=>` (less, equal, high-bit `0x80 > 0x7f`)!
// ON-LABEL: cir.func dso_local @_Z15pos_sv_threewayv
// ON-NOT: _ZStss
// ON: cir.const #cir.const_record<{#cir.int<-1> : !s8i}>
// ON: cir.const #cir.const_record<{#cir.int<0> : !s8i}>
// ON: cir.const #cir.const_record<{#cir.int<1> : !s8i}>
// ON: cir.return
int pos_sv_threeway() {
  std::string_view a("abc", 3);
  std::string_view b("abd", 3);
  std::string_view hi("\x80", 1);
  std::string_view lo("\x7f", 1);
  return (a < b) + ((a <=> a) == 0) + (hi > lo);
}

// 2. Positive: `std::string` `<=>` (`ThreeWayStrStr`, `ThreeWayStrCStr`,
//    `ThreeWayCStrStr`, plus empty vs non-empty size-interval `<=>`)!
// ON-LABEL: cir.func dso_local @_Z16pos_str_threewayc
// ON-NOT: _ZStss
// ON: cir.const #cir.const_record<{#cir.int<-1> : !s8i}>
// ON: cir.const #cir.const_record<{#cir.int<1> : !s8i}>
// ON: cir.const #cir.const_record<{#cir.int<0> : !s8i}>
// ON: cir.const #cir.const_record<{#cir.int<-1> : !s8i}>
// ON: cir.return
int pos_str_threeway(char ch) {
  std::string a("alpha");
  std::string b("beta");
  std::string dyn;
  dyn.push_back(ch);
  std::string emp;
  return (a < b) + (b > "alpha") + (("alpha" <=> a) == 0) + (emp < dyn);
}

// 3. Negative: runtime `string_view` `<=>` MUST NOT fold!
// ON-LABEL: cir.func dso_local @_Z15neg_rt_threewaySt17basic_string_viewIcSt11char_traitsIcEE
// ON: _ZStss
bool neg_rt_threeway(std::string_view rt) {
  std::string_view a("abc", 3);
  return rt < a;
}

// OFF-LABEL: cir.func dso_local @_Z15pos_sv_threewayv
// OFF: _ZStss
