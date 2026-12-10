// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-models-audited=libc++ \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt` folds `basic_string::compare(pos1, n1, ...)`
// (`StdMember::CompareSub`) across C-string, pointer+length, string, and
// 5-arg substring-vs-substring overloads when contents and bounds are proven,
// while preserving raw non-zero return magnitudes, out-of-range `pos1`/`pos2`,
// and `n2 > literal.size()`.

namespace std {
inline namespace __1 {
using size_t = __SIZE_TYPE__;
template <class T> struct char_traits {};
template <class T> struct allocator {};
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  C *p_;
  size_t n_, c_;

public:
  basic_string(const C *);
  ~basic_string();
  int compare(size_t pos1, size_t n1, const C *s) const;
  int compare(size_t pos1, size_t n1, const C *s, size_t n2) const;
  int compare(size_t pos1, size_t n1, const basic_string &str) const;
  int compare(size_t pos1, size_t n1, const basic_string &str, size_t pos2,
              size_t n2) const;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Positive: 3-arg `compare(0, 5, "HTTP/") == 0` -> folds to `0`!
// ON-LABEL: cir.func dso_local @_Z13pos_cmp_cstr_v(
// ON-NOT: 7compareE
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z13pos_cmp_cstr_v(
// OFF: 7compareE
bool pos_cmp_cstr_() {
  std::string s("HTTP/1.1");
  return s.compare(0, 5, "HTTP/") == 0;
}

// 2. Positive: 4-arg `compare(5, 3, "1.1extra", 3) == 0` -> folds to `0`!
// ON-LABEL: cir.func dso_local @_Z16pos_cmp_cstr_n2_v(
// ON-NOT: 7compareE
// ON: cir.return
bool pos_cmp_cstr_n2_() {
  std::string s("HTTP/1.1");
  return s.compare(5, 3, "1.1extra", 3) == 0;
}

// 3. Positive: 3-arg `compare(0, 3, other) < 0` (sign-tested unequal) -> folds!
// ON-LABEL: cir.func dso_local @_Z12pos_cmp_str_v(
// ON-NOT: 7compareE
// ON: cir.return
bool pos_cmp_str_() {
  std::string s("abcde");
  std::string o("abd");
  return s.compare(0, 3, o) < 0;
}

// 4. Positive: 5-arg `compare(2, 3, other, 1, 3) == 0` -> folds!
// ON-LABEL: cir.func dso_local @_Z15pos_cmp_subsub_v(
// ON-NOT: 7compareE
// ON: cir.return
bool pos_cmp_subsub_() {
  std::string s("xxcdexx");
  std::string o("zcdez");
  return s.compare(2, 3, o, 1, 3) == 0;
}

// 5. Negative: raw `int` return on unequal strings -> MUST NOT fold magnitude!
// ON-LABEL: cir.func dso_local @_Z16neg_raw_unequal_v(
// ON: 7compareE
int neg_raw_unequal_() {
  std::string s("abc");
  return s.compare(0, 2, "az");
}

// 6. Negative: out-of-range `pos1 > size()` -> MUST preserve throw!
// ON-LABEL: cir.func dso_local @_Z13neg_oob_pos1_v(
// ON: 7compareE
bool neg_oob_pos1_() {
  std::string s("abc");
  return s.compare(9, 1, "a") == 0;
}

// 7. Negative: out-of-range `pos2 > other.size()` -> MUST preserve throw!
// ON-LABEL: cir.func dso_local @_Z13neg_oob_pos2_v(
// ON: 7compareE
bool neg_oob_pos2_() {
  std::string s("abc");
  std::string o("xy");
  return s.compare(0, 1, o, 9, 1) == 0;
}

// 8. Negative: `n2 > literal.size()` -> MUST NOT read past NUL!
// ON-LABEL: cir.func dso_local @_Z11neg_oob_n2_v(
// ON: 7compareE
bool neg_oob_n2_() {
  std::string s("abc");
  return s.compare(0, 3, "ab", 5) == 0;
}
