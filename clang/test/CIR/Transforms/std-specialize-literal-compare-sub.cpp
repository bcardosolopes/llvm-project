// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-models-audited=libc++ \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdSpecialize` folds `basic_string::compare(pos1, n1, ...)`
// (`StdMember::CompareSub`) inside literal-specialized `.spec.` clones across
// C-string, pointer+length, string, and 5-arg substring-vs-substring
// overloads, while preserving raw non-zero return magnitudes, out-of-range
// `pos1`/`pos2`, and `n2 > literal.size()`.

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

__attribute__((noinline)) static bool h_cstr(const std::string &s) {
  return s.compare(0, 5, "HTTP/") == 0;
}
__attribute__((noinline)) static bool h_cstr_n2(const std::string &s) {
  return s.compare(5, 3, "1.1extra", 3) == 0;
}
__attribute__((noinline)) static bool h_str(const std::string &s,
                                            const std::string &o) {
  return s.compare(0, 3, o) < 0;
}
__attribute__((noinline)) static bool h_subsub(const std::string &s,
                                               const std::string &o) {
  return s.compare(2, 3, o, 1, 3) == 0;
}
__attribute__((noinline)) static int h_raw(const std::string &s) {
  return s.compare(0, 2, "az");
}
__attribute__((noinline)) static bool h_oob1(const std::string &s) {
  return s.compare(9, 1, "a") == 0;
}
__attribute__((noinline)) static bool h_oob_n2(const std::string &s) {
  return s.compare(0, 3, "ab", 5) == 0;
}

// ON-LABEL: cir.func {{.*}}@_ZL6h_cstr{{.*}}.spec.
// ON-NOT: 7compareE
// ON: cir.return
// ON-LABEL: cir.func {{.*}}@_ZL9h_cstr_n2{{.*}}.spec.
// ON-NOT: 7compareE
// ON: cir.return
// ON-LABEL: cir.func {{.*}}@_ZL5h_str{{.*}}.spec.
// ON-NOT: 7compareE
// ON: cir.return
// ON-LABEL: cir.func {{.*}}@_ZL8h_subsub{{.*}}.spec.
// ON-NOT: 7compareE
// ON: cir.return
// ON-LABEL: cir.func {{.*}}@_Z7run_negv(
// ON: @_ZL5h_raw
// ON: @_ZL6h_oob1
// ON: @_ZL8h_oob_n2
// ON-NOT: .spec.
// OFF-NOT: .spec.

bool run_pos() {
  std::string http("HTTP/1.1");
  std::string a("abcde"), b("abd");
  std::string x("xxcdexx"), y("zcdez");
  return h_cstr(http) && h_cstr_n2(http) && h_str(a, b) && h_subsub(x, y);
}

int run_neg() {
  std::string s("abc");
  return h_raw(s) + (int)h_oob1(s) + (int)h_oob_n2(s);
}
