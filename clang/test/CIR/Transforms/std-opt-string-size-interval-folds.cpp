// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `StdContainerOpt` size-interval string folds when contents are
// unknown (runtime characters):
// - disjoint-size `operator==` folds to `false`, empty `== ""` folds to `true`;
// - empty vs non-empty `<`, `<=`, `>`, `>=`, and sign-tested `compare` fold;
// - `starts_with`/`ends_with`/`contains` fold on empty strings (even dynamic
//   `char`), empty literal `""` (`true`), and `size.hi < needle.size()`
//   (`false`);
// - overlapping size intervals, non-literal `const char *`, and raw magnitude
//   `compare` results stay unfolded.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};

template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct __long {
    size_t __cap_, __size_;
    C *__data_;
  };
  struct __short {
    unsigned char __size_;
    C __data_[23];
  };
  union {
    __long __l;
    __short __s;
  };

public:
  basic_string() noexcept;
  ~basic_string();
  void push_back(C c);
  int compare(const basic_string &o) const noexcept;
  int compare(const C *s) const noexcept;
  bool starts_with(C c) const noexcept;
  bool starts_with(const C *s) const noexcept;
  bool ends_with(const C *s) const noexcept;
  bool contains(const C *s) const noexcept;
};
using string = basic_string<char>;

template <class C, class Traits, class Alloc>
bool operator==(const basic_string<C, Traits, Alloc> &a,
                const basic_string<C, Traits, Alloc> &b) noexcept;
template <class C, class Traits, class Alloc>
bool operator==(const basic_string<C, Traits, Alloc> &a, const C *b) noexcept;
template <class C, class Traits, class Alloc>
bool operator<(const basic_string<C, Traits, Alloc> &a, const C *b) noexcept;
template <class C, class Traits, class Alloc>
bool operator>(const basic_string<C, Traits, Alloc> &a, const C *b) noexcept;
template <class C, class Traits, class Alloc>
bool operator<=(const C *a, const basic_string<C, Traits, Alloc> &b) noexcept;
} // namespace __1
} // namespace std

// 1. Disjoint-size `==` on dynamic char (size=[1,1] vs "http" len 4) -> false.
// ON-LABEL: cir.func dso_local @_Z19fold_disjoint_eq_csc(
// ON-NOT: @_ZNSt3__1eq
// ON: cir.const #false
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z19fold_disjoint_eq_csc(
// OFF: cir.call @_ZNSt3__1eq
bool fold_disjoint_eq_cs(char c) {
  std::string s;
  s.push_back(c);
  return s == "http";
}

// 2. Disjoint-size `a == b` (size=[1,1] vs size=[2,2], unknown bytes) -> false.
// ON-LABEL: cir.func dso_local @_Z20fold_disjoint_eq_strcc(
// ON-NOT: @_ZNSt3__1eq
// ON: cir.const #false
// ON: cir.return
bool fold_disjoint_eq_str(char a, char b) {
  std::string s1, s2;
  s1.push_back(a);
  s2.push_back(a);
  s2.push_back(b);
  return s1 == s2;
}

// 3. Non-empty vs "" relational (`s > ""` -> true, `s < ""` -> false,
//    `"" <= s` -> true) with unknown byte `c`.
// ON-LABEL: cir.func dso_local @_Z18fold_empty_rel_opsc(
// ON-NOT: @_ZNSt3__1gt
// ON-NOT: @_ZNSt3__1lt
// ON-NOT: @_ZNSt3__1le
// ON: cir.const #true
// ON: cir.return
bool fold_empty_rel_ops(char c) {
  std::string s;
  s.push_back(c);
  bool g = (s > "");
  bool l = (s < "");
  bool le = ("" <= s);
  return g && !l && le;
}

// 4. Sign-tested `compare("") > 0` on non-empty dynamic string -> folds to `1`.
// ON-LABEL: cir.func dso_local @_Z21fold_compare_nonemptyc(
// ON-NOT: 7compareEPKc
// ON: cir.const #cir.int<1> : !s32i
// ON: cir.return
bool fold_compare_nonempty(char c) {
  std::string s;
  s.push_back(c);
  return s.compare("") > 0;
}

// 5. `starts_with` / `ends_with` / `contains` size-interval & empty proofs:
//    - empty `s.starts_with(dynamic_c)` -> false;
//    - dynamic `s` (size=[0,1]) `starts_with("https://")` -> false;
//    - dynamic `s` `ends_with("")` -> true;
//    - dynamic `s` `contains("ab")` -> false.
// ON-LABEL: cir.func dso_local @_Z21fold_prefix_size_testbc(
// ON-NOT: 11starts_with
// ON-NOT: 9ends_with
// ON-NOT: 8contains
// ON: cir.return
bool fold_prefix_size_test(bool cond, char c) {
  std::string empty;
  bool a = empty.starts_with(c);
  std::string s;
  if (cond)
    s.push_back(c);
  bool b = s.starts_with("https://");
  bool d = s.ends_with("");
  bool e = s.contains("ab");
  return !a && !b && d && !e;
}

// 6. Negative: overlapping size (size=[1,1] vs "x" len 1) stays unfolded.
// ON-LABEL: cir.func dso_local @_Z17neg_same_size_eq_c(
// ON: cir.call @_ZNSt3__1eq
// ON: cir.return
bool neg_same_size_eq_(char c) {
  std::string s;
  s.push_back(c);
  return s == "x";
}

// 7. Negative: raw magnitude of `compare("")` observed directly stays unfolded.
// ON-LABEL: cir.func dso_local @_Z20neg_compare_raw_val_c(
// ON: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareEPKc
// ON: cir.return
int neg_compare_raw_val_(char c) {
  std::string s;
  s.push_back(c);
  return s.compare("");
}

// 8. Negative: dynamic `const char *` pointer stays unfolded (may be non-empty
//    or arbitrary runtime string).
// ON-LABEL: cir.func dso_local @_Z19neg_dynamic_needle_cPKc(
// ON: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE11starts_withEPKc
// ON: cir.return
bool neg_dynamic_needle_(char c, const char *p) {
  std::string s;
  s.push_back(c);
  return s.starts_with(p);
}
