// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdSpecialize` (`makeLiteralStringKind`) folds C++20 `operator<=>`
// returning `std::strong_ordering` (`ThreeWayViewView`, `ThreeWayStrStr`,
// `ThreeWayStrCStr`, `ThreeWayCStrStr`) inside `.spec.` clones to ABI-exact
// `#cir.const_record` constants read from Clang's AST, while keeping runtime
// comparisons uncloned.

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
};
using string = basic_string<char>;
} // namespace __cxx11
strong_ordering operator<=>(const string &a, const string &b) noexcept;
strong_ordering operator<=>(const string &a, const char *b) noexcept;
strong_ordering operator<=>(const char *a, const string &b) noexcept;
} // namespace std

static constexpr char kRef[] = "beta";
static constexpr std::string_view kRefView(kRef, 4);

// 1. Positive: specialized `string_view` `<=>` vs global & local literal!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL12spec_sv_3waySt17basic_string_viewIcSt11char_traitsIcEE.spec.
// ON-NOT: _ZStss
// ON-DAG: cir.const #cir.const_record<{#cir.int<-1> : !s8i}>
// ON-DAG: cir.const #cir.const_record<{#cir.int<1> : !s8i}>
// ON: cir.return
__attribute__((noinline)) static int spec_sv_3way(std::string_view p) {
  return (p < kRefView) + (kRefView > p);
}

// 2. Positive: specialized `const std::string &` `<=>` vs C-string & string!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL13spec_str_3wayRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEES6_.spec.
// ON-NOT: _ZStss
// ON-DAG: cir.const #cir.const_record<{#cir.int<-1> : !s8i}>
// ON-DAG: cir.const #cir.const_record<{#cir.int<0> : !s8i}>
// ON-DAG: cir.const #cir.const_record<{#cir.int<1> : !s8i}>
// ON: cir.return
__attribute__((noinline)) static int spec_str_3way(const std::string &a,
                                                   const std::string &b) {
  return (a < b) + (("alpha" <=> a) == 0) + (b > "alpha");
}

// 3. Negative: unspecialized runtime `string_view` MUST NOT fold!
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL11neg_sv_3waySt17basic_string_viewIcSt11char_traitsIcEES2_(
// ON: _ZStss
__attribute__((noinline)) static bool neg_sv_3way(std::string_view a,
                                                  std::string_view b) {
  return a < b;
}

int driver(std::string_view rt) {
  std::string_view sv("alpha", 5);
  std::string s1("alpha");
  std::string s2("beta");
  return spec_sv_3way(sv) + spec_str_3way(s1, s2) + neg_sv_3way(sv, rt);
}

// OFF-NOT: .spec.
