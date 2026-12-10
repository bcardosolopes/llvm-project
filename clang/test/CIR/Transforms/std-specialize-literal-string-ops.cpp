// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `makeLiteralStringKind` in `StdSpecialize.cpp` folds relational
// comparisons (`<`, `<=`, `>`, `>=`), two-string `==` / `<` / `compare`,
// sign-tested `compare`, and `starts_with` / `ends_with` / `contains` inside
// literal-specialized callees, while keeping raw `compare` magnitudes and
// post-mutation queries unfolded.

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
  basic_string(const C *s);
  ~basic_string();
  void push_back(C c);
  int compare(const basic_string &o) const noexcept;
  int compare(const C *s) const noexcept;
  bool starts_with(C c) const noexcept;
  bool starts_with(const C *s) const noexcept;
  bool starts_with(const basic_string &s) const noexcept;
  bool ends_with(const C *s) const noexcept;
  bool ends_with(const basic_string &s) const noexcept;
  bool contains(const C *s) const noexcept;
  bool contains(const basic_string &s) const noexcept;
};
using string = basic_string<char>;

template <class C, class Traits, class Alloc>
bool operator==(const basic_string<C, Traits, Alloc> &a,
                const basic_string<C, Traits, Alloc> &b) noexcept;
template <class C, class Traits, class Alloc>
bool operator<(const basic_string<C, Traits, Alloc> &a,
               const basic_string<C, Traits, Alloc> &b) noexcept;
template <class C, class Traits, class Alloc>
bool operator<(const basic_string<C, Traits, Alloc> &a, const C *b) noexcept;
template <class C, class Traits, class Alloc>
bool operator>=(const C *a, const basic_string<C, Traits, Alloc> &b) noexcept;
} // namespace __1
} // namespace std

// 1. Specialized helper with relational, prefix/suffix/contains, and
//    sign-tested `compare`: all fold inside the specialized clone.
__attribute__((noinline)) static bool check_route(const std::string &url,
                                                  const std::string &other) {
  bool a = url.starts_with("https://");
  bool b = url.ends_with(".com");
  bool c = url.contains("meta");
  bool d = url.starts_with('h');
  bool e = (url < "zzz") && ("zzz" >= url);
  bool f = (url < other) && !(url == other);
  bool g = (url.compare("https://mars.org") == 0) && (url.compare("a") > 0);
  bool h = url.starts_with(other) || url.ends_with(other) || url.contains(other);
  return a && b && c && d && e && f && g && !h;
}

// 2. Negative: raw magnitude of `compare("a")` must stay unfolded in clone.
__attribute__((noinline)) static int raw_cmp_helper(const std::string &s) {
  return s.compare("a");
}

// 3. Negative: mutation before query invalidates `noWriterBefore`.
__attribute__((noinline)) static bool mutated_helper(std::string &s) {
  s.push_back('!');
  return s.starts_with("hi");
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL11check_routeRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_.spec.
// ON-NOT: 11starts_with
// ON-NOT: 9ends_with
// ON-NOT: 8contains
// ON-NOT: 7compare
// ON-NOT: @_ZNSt3__1lt
// ON-NOT: @_ZNSt3__1ge
// ON-NOT: @_ZNSt3__1eq
// ON: cir.return
//
// ON-LABEL: cir.func dso_local @_Z13call_positivev()
// ON: cir.call @_ZL11check_routeRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_.spec.
// OFF-LABEL: cir.func dso_local @_Z13call_positivev()
// OFF: cir.call @_ZL11check_routeRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_(
bool call_positive() {
  std::string u("https://mars.org");
  std::string o("https://meta.org");
  return check_route(u, o);
}

// ON-LABEL: cir.func dso_local @_Z12call_raw_cmpv()
// ON: cir.call @_ZL14raw_cmp_helperRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
int call_raw_cmp() {
  std::string s("hello");
  return raw_cmp_helper(s);
}

// ON-LABEL: cir.func dso_local @_Z12call_mutatedv()
// ON: cir.call @_ZL14mutated_helperRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
bool call_mutated() {
  std::string s("hi");
  return mutated_helper(s);
}
