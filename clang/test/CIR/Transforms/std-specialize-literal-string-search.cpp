// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `makeLiteralStringKind` in `StdSpecialize.cpp` folds `find`,
// `rfind`, `find_first_of`, `find_last_of`, `find_first_not_of`, and
// `find_last_not_of` (`char`, `const char *` 2-arg and 3-arg, and two-string
// literal params) inside specialized callees, while keeping dynamic `pos` /
// dynamic `const char *` and mutated second-string queries unfolded.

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
  static constexpr size_t npos = ~size_t(0);
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  void push_back(C c);
  size_t find(C c, size_t pos = 0) const noexcept;
  size_t find(const C *s, size_t pos = 0) const noexcept;
  size_t find(const C *s, size_t pos, size_t count) const noexcept;
  size_t find(const basic_string &s, size_t pos = 0) const noexcept;
  size_t rfind(C c, size_t pos = npos) const noexcept;
  size_t find_first_of(const C *s, size_t pos = 0) const noexcept;
  size_t find_first_of(const C &c) const noexcept;
  size_t find_last_of(const C *s, size_t pos = npos) const noexcept;
  size_t find_last_of(const C &c) const noexcept;
  size_t find_first_not_of(C c, size_t pos = 0) const noexcept;
  size_t find_last_not_of(C c, size_t pos = npos) const noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

static constexpr char kColon = ':';

// 1. Positive: specialized helper with all six search methods (including 3-arg
//    `find(cstr, pos, cnt)`, two-string `url.find(host)`, 1-arg `const char &`,
//    and `npos` miss).
__attribute__((noinline)) static size_t parse_url(const std::string &url,
                                                  const std::string &host) {
  size_t a = url.find("://");
  size_t b = url.find('/', 8);
  size_t c = url.find("metaXXX", 0, 4);
  size_t d = url.find(host);
  size_t e = url.rfind('/');
  size_t f = url.find_first_of(":/");
  size_t g = url.find_last_of("./");
  size_t h = url.find_first_not_of('h');
  size_t i = url.find_last_not_of('i');
  size_t j = url.find_first_of(kColon) + url.find_last_of(kColon);
  size_t miss = (url.find("nope") == std::string::npos) ? 1 : 0;
  return a + b + c + d + e + f + g + h + i + j + miss;
}

// 2. Negative: dynamic `pos` stays unfolded (not specialized).
__attribute__((noinline)) static size_t dyn_pos_find(const std::string &s,
                                                     size_t pos) {
  return s.find('a', pos);
}

// 3. Negative: `other` mutated before `s.find(other)` invalidates `literalFor`.
__attribute__((noinline)) static size_t mutated_other_find(const std::string &s,
                                                           std::string &other) {
  other.push_back('!');
  return s.find(other);
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL9parse_urlRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_.spec.
// ON-NOT: 4findE
// ON-NOT: 5rfindE
// ON-NOT: 13find_first_ofE
// ON-NOT: 12find_last_ofE
// ON-NOT: 17find_first_not_ofE
// ON-NOT: 16find_last_not_ofE
// ON: cir.return
//
// ON-LABEL: cir.func dso_local @_Z13call_parse_okv()
// ON: cir.call @_ZL9parse_urlRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_.spec.
// OFF-LABEL: cir.func dso_local @_Z13call_parse_okv()
// OFF: cir.call @_ZL9parse_urlRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_(
size_t call_parse_ok() {
  std::string u("https://mars.org/api");
  std::string h("mars.org");
  return parse_url(u, h);
}

// ON-LABEL: cir.func dso_local @_Z12call_dyn_posm(
// ON: cir.call @_ZL12dyn_pos_findRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEm(
size_t call_dyn_pos(size_t p) {
  std::string s("abc");
  return dyn_pos_find(s, p);
}

// ON-LABEL: cir.func dso_local @_Z14call_mut_otherv()
// ON: cir.call @_ZL18mutated_other_findRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEERS5_(
size_t call_mut_other() {
  std::string s("hello!");
  std::string o("lo");
  return mutated_other_find(s, o);
}
