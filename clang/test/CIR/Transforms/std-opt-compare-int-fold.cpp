// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies StdContainerOpt Action::FoldCompareInt folds `basic_string::compare`
// (`CompareStr` and `CompareCStr`):
// 1. Equal strings always fold to exact `0` (even when the raw `int` is
//    returned directly).
// 2. Unequal strings fold to `-1`/`+1` ONLY when every user tests solely the
//    sign against `0` (`== 0`, `!= 0`, `< 0`, `> 0`, `if (s.compare(...))`).
// 3. Unequal strings whose raw `int` magnitude is observed (returned directly
//    or compared against `-1`) MUST NOT fold (falls back to specialization).

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct __long { size_t __cap_, __size_; C *__data_; };
  struct __short { unsigned char __size_; C __data_[23]; };
  union { __long __l; __short __s; } __r_;

public:
  basic_string() noexcept;
  basic_string(const C *s);
  basic_string(const C *s, size_t n);
  ~basic_string();
  int compare(const basic_string &other) const noexcept;
  int compare(const C *s) const noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Positive: equal strings fold to exact `0` even when raw `int` is returned!
// CIR-LABEL: cir.func dso_local @_Z14pos_cmp_eq_rawv
// CIR-NOT: 7compareE
// CIR: cir.const #cir.int<0> : !s32i
// CIR: cir.return
int pos_cmp_eq_raw() {
  std::string s("hello");
  return s.compare("hello");
}

// 2. Positive: unequal strings with sign-only tests fold to `-1` / `+1`!
// CIR-LABEL: cir.func dso_local @_Z16pos_cmp_sign_allv
// CIR-NOT: 7compareE
// CIR: cir.return
int pos_cmp_sign_all() {
  std::string a("alpha");
  std::string b("beta");
  std::string hi("\x80");
  int r = 0;
  if (a.compare(b) < 0)
    r += 1;
  if (b.compare(a) > 0)
    r += 2;
  if (a.compare("alpha") == 0)
    r += 4;
  if (hi.compare("\x7f") > 0)
    r += 8;
  return r;
}

// 3. NEGATIVE: unequal strings with raw `int` returned MUST NOT fold!
// CIR-LABEL: cir.func dso_local @_Z15neg_cmp_raw_retv
// CIR: 7compareEPKc
// CIR: cir.return
int neg_cmp_raw_ret() {
  std::string s("alpha");
  return s.compare("zeta");
}

// 4. NEGATIVE: unequal strings compared against `-1` (non-zero) MUST NOT fold!
// CIR-LABEL: cir.func dso_local @_Z18neg_cmp_vs_neg_onev
// CIR: 7compareEPKc
// CIR: cir.return
bool neg_cmp_vs_neg_one() {
  std::string s("alpha");
  return s.compare("zeta") == -1;
}

// OFF-LABEL: cir.func dso_local @_Z14pos_cmp_eq_rawv
// OFF: 7compareEPKc
