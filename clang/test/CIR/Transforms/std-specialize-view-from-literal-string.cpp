// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdSpecialize.cpp` folds views borrowed inside `.spec.` clones
// from literal-specialized `std::string` parameters (`ToView` and
// `folly::Range(const std::string &)`), including trims and comparisons, while
// blocking folding whenever `const_cast<char *>` writes through `sv.data()`,
// `s.data()`, a second view borrow, or parameter mutation are possible.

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
  basic_string(const CharT *s, const Alloc &a = Alloc()) noexcept;
  ~basic_string() noexcept;
  void reserve();
  size_t size() const noexcept;
  const CharT *data() const noexcept;
  operator basic_string_view<CharT, Traits>() const noexcept;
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

// 1. Positive: `ToView` + `remove_prefix(5)` inside `.spec.` folds `size()`
//    (-> 8) and `sv == "v1/users"` (-> true)!
__attribute__((noinline)) static int
spec_toview_trim(const std::string &s) {
  std::string_view sv = s;
  sv.remove_prefix(5);
  return (int)sv.size() + (sv == std::string_view("v1/users", 8));
}

// 2. Positive: `folly::StringPiece(const std::string &)` inside `.spec.` folds
//    `sp.size()` (-> 13)!
__attribute__((noinline)) static std::size_t
spec_range_from_str(const std::string &s) {
  folly::StringPiece sp(s);
  return sp.size();
}

// 3. Adversarial negative: `const_cast<char *>(sv.data())[0] = 'X'` inside
//    `.spec.` MUST block `sv ==` folding!
__attribute__((noinline)) static bool
spec_neg_constcast_sv(const std::string &s) {
  std::string_view sv = s;
  const_cast<char *>(sv.data())[0] = 'X';
  return sv == std::string_view("/api/v1/users", 13);
}

// 4. Adversarial negative: `const_cast<char *>(s.data())[0] = 'X'` inside
//    `.spec.` MUST block `sv ==` folding!
__attribute__((noinline)) static bool
spec_neg_constcast_s(const std::string &s) {
  std::string_view sv = s;
  const_cast<char *>(s.data())[0] = 'X';
  return sv == std::string_view("/api/v1/users", 13);
}

// 5. Adversarial negative: second `ToView` borrow `sv2` inside `.spec.` MUST
//    block `sv ==` folding!
__attribute__((noinline)) static bool
spec_neg_second_borrow(const std::string &s) {
  std::string_view sv = s;
  std::string_view sv2 = s;
  const_cast<char *>(sv2.data())[0] = 'X';
  return sv == std::string_view("/api/v1/users", 13);
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL16spec_toview_trimRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE.spec.
// ON-NOT: 4sizeEv
// ON-NOT: _ZSteq
// ON: cir.const #cir.int<9>
// ON: cir.return
//
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL19spec_range_from_strRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE.spec.
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<13>
// ON: cir.return
//
// The three const_cast / second-borrow negatives must keep `_ZSteq` unfolded
// (and stay uncloned since no folds fire inside them).
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL21spec_neg_constcast_svRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE(
// ON: _ZSteq
//
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL20spec_neg_constcast_sRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE(
// ON: _ZSteq
//
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL22spec_neg_second_borrowRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE(
// ON: _ZSteq
int call_all() {
  std::string a("/api/v1/users");
  std::string b("/api/v1/users");
  std::string c("/api/v1/users");
  std::string d("/api/v1/users");
  std::string e("/api/v1/users");
  return spec_toview_trim(a) + (int)spec_range_from_str(b) +
         spec_neg_constcast_sv(c) + spec_neg_constcast_s(d) +
         spec_neg_second_borrow(e);
}

// OFF-NOT: .spec.
