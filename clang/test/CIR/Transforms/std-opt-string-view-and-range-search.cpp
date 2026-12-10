// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `StdContainerOpt` resolves local `std::basic_string_view<char>`
// arguments (`CtorDefault`, `CtorCStr`, `CtorCStrLen`, directly or through a
// single-copy temporary) to fold `std::string::starts_with`, `ends_with`,
// `contains`, `find`, `rfind`, `find_first_of`, `find_last_of`,
// `find_first_not_of`, `find_last_not_of`, and `compare(sv)` for both known
// contents and `SizeInterval` bounds, while rejecting mutated/escaped views
// and raw non-zero `compare` return values.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  const C *__data_;
  size_t __size_;

public:
  static constexpr size_t npos = -1;
  basic_string_view() noexcept;
  basic_string_view(const C *s);
  basic_string_view(const C *s, size_t n);
  void remove_prefix(size_t n) noexcept;
};
using string_view = basic_string_view<char>;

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
  enum { __min_cap = 23 };

public:
  static constexpr size_t npos = -1;
  basic_string() noexcept;
  basic_string(const C *s);
  basic_string(const C *s, size_t n);
  ~basic_string();
  bool starts_with(basic_string_view<C, Traits> sv) const noexcept;
  bool ends_with(basic_string_view<C, Traits> sv) const noexcept;
  bool contains(basic_string_view<C, Traits> sv) const noexcept;
  size_t find(basic_string_view<C, Traits> sv, size_t pos = 0) const noexcept;
  size_t rfind(basic_string_view<C, Traits> sv, size_t pos = npos) const noexcept;
  size_t find_first_of(basic_string_view<C, Traits> sv, size_t pos = 0) const noexcept;
  size_t find_last_of(basic_string_view<C, Traits> sv, size_t pos = npos) const noexcept;
  size_t find_first_not_of(basic_string_view<C, Traits> sv, size_t pos = 0) const noexcept;
  size_t find_last_not_of(basic_string_view<C, Traits> sv, size_t pos = npos) const noexcept;
  int compare(basic_string_view<C, Traits> sv) const noexcept;
  // `const basic_string_view &` overloads (mirroring GNU `libstdc++` member
  // templates `find(const _Tp &, pos)` and `compare(const _Tp &)`).
  template <class T> size_t find(const T &sv, size_t pos = 0) const noexcept;
  template <class T> int compare(const T &sv) const noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

extern void escape_sv(std::string_view &);

// 1. Known contents: all affix, search, and sign-tested `compare` calls fold
//    with named and inline temporary `std::string_view` arguments.
// ON-LABEL: cir.func dso_local @_Z16str_sv_known_allv()
// ON-NOT: 11starts_with
// ON-NOT: 9ends_with
// ON-NOT: 8contains
// ON-NOT: 4find
// ON-NOT: 5rfind
// ON-NOT: 13find_first_of
// ON-NOT: 12find_last_of
// ON-NOT: 17find_first_not_of
// ON-NOT: 16find_last_not_of
// ON-NOT: 7compare
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z16str_sv_known_allv()
// OFF: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE11starts_withENS_17basic_string_viewIcS2_EE
size_t str_sv_known_all() {
  std::string s("https://mars.org/api");
  std::string_view pre("https://");
  std::string_view suf("/api");
  std::string_view mid("mars");
  std::string_view sep(":/.");
  std::string_view exact("https://mars.org/api");
  std::string_view less("zzzz");
  size_t r = 0;
  r += s.starts_with(pre) ? 1 : 0;
  r += s.ends_with(suf) ? 2 : 0;
  r += s.contains(std::string_view("mars.org")) ? 4 : 0;
  r += s.find(mid);
  r += s.rfind(std::string_view("/"));
  r += s.find_first_of(sep);
  r += s.find_last_of(sep);
  r += s.find_first_not_of(std::string_view("htps"));
  r += s.find_last_not_of(std::string_view("api"));
  r += (s.compare(exact) == 0) ? 10 : 0;
  r += (s.compare(less) < 0) ? 20 : 0;
  return r;
}

// 2. Unknown contents `SizeInterval`: `s` length 3 vs runtime `sv(p, 8)` and
//    default-constructed empty `sv` -> `starts_with`, `find`, `compare` fold!
// ON-LABEL: cir.func dso_local @_Z18str_sv_size_boundsPKcS0_(
// ON-NOT: 11starts_with
// ON-NOT: 4find
// ON-NOT: 7compare
// ON: cir.return
size_t str_sv_size_bounds(const char *a, const char *b) {
  std::string s(a, 3);
  std::string_view long_sv(b, 8);
  std::string_view empty_sv;
  size_t r = 0;
  r += s.starts_with(long_sv) ? 1 : 0;
  r += (s.find(long_sv) == std::string::npos) ? 2 : 0;
  r += s.starts_with(empty_sv) ? 4 : 0;
  r += (s.compare(empty_sv) > 0) ? 8 : 0;
  return r;
}

// 3. Soundness negative 1: runtime-mutated `sv` (`remove_prefix(k)`) MUST stay
//    unfolded.
// ON-LABEL: cir.func dso_local @_Z18neg_sv_mutated_pfsm(
// ON: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE11starts_withENS_17basic_string_viewIcS2_EE
// ON: cir.return
bool neg_sv_mutated_pfs(size_t k) {
  std::string s("https://mars.org");
  std::string_view sv("Xhttps://");
  sv.remove_prefix(k);
  return s.starts_with(sv);
}

// 4. Soundness negative 2: escaped `sv` MUST stay unfolded.
// ON-LABEL: cir.func dso_local @_Z19neg_sv_escaped_argqv()
// ON: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE11starts_withENS_17basic_string_viewIcS2_EE
// ON: cir.return
bool neg_sv_escaped_argq() {
  std::string s("https://mars.org");
  std::string_view sv("https://");
  escape_sv(sv);
  return s.starts_with(sv);
}

// 5. Soundness negative 3: raw non-zero `compare(sv)` return MUST stay unfolded
//    (magnitude is implementation-defined).
// ON-LABEL: cir.func dso_local @_Z18neg_sv_raw_comparev()
// ON: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareENS_17basic_string_viewIcS2_EE
// ON: cir.return
int neg_sv_raw_compare() {
  std::string s("abc");
  std::string_view sv("xyz");
  return s.compare(sv);
}

// 6. `const basic_string_view &` overloads (GNU `libstdc++` member-template
//    pattern) sharing one local `sv` across multiple calls -> all fold!
// ON-LABEL: cir.func dso_local @_Z19str_sv_const_ref_okv()
// ON-NOT: 4find
// ON-NOT: 7compare
// ON: cir.return
size_t str_sv_const_ref_ok() {
  std::string s("https://mars.org");
  std::string_view sv("mars");
  size_t pos = s.find<std::string_view>(sv);
  int eq = (s.compare<std::string_view>(sv) == 0) ? 1 : 0;
  return pos + eq;
}
