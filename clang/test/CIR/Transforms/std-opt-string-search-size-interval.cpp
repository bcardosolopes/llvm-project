// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `StdContainerOpt` folds `find`, `rfind`, `find_first_of`,
// `find_last_of`, `find_first_not_of`, and `find_last_not_of` from
// `SizeInterval` alone when `contents` are unknown (pattern longer than
// `size.max`, `pos` out of range, empty `""` pattern/set), while keeping
// potentially matching searches and dynamic `const char *` arguments unfolded.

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
  size_t find(C c, size_t pos = 0) const noexcept;
  size_t find(const C *s, size_t pos = 0) const;
  size_t find(const C *s, size_t pos, size_t count) const;
  size_t find(const basic_string &s, size_t pos = 0) const noexcept;
  size_t rfind(C c, size_t pos = npos) const noexcept;
  size_t rfind(const C *s, size_t pos = npos) const;
  size_t find_first_of(C c, size_t pos = 0) const noexcept;
  size_t find_first_of(const C *s, size_t pos = 0) const;
  size_t find_last_of(const C *s, size_t pos = npos) const;
  size_t find_first_not_of(const C *s, size_t pos = 0) const;
  size_t find_last_not_of(const C *s, size_t pos = npos) const;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Positive: branch-joined `s` (`size = [2, 3]`, unknown contents):
//    - `s.find("abcd", 0)` -> `npos` (`4 > 3`)
//    - `s.find("ab", 2)` -> `npos` (`2 + 2 > 3`)
//    - `s.find('x', 3)` -> `npos` (`pos >= sMax`)
//    - `s.rfind("abcd")` -> `npos` (`4 > 3`)
//    - `s.find("", 2)` -> `2` (`pos <= sMin`)
//    - `s.find_first_of("")` -> `npos`
//    - `s.find_last_of("")` -> `npos`
//    - `s.find_first_not_of("", 1)` -> `1` (`pos < sMin`)
//    - `s.find_last_not_of("", 1)` -> `1` (`pos < sMin`)
// ON-LABEL: cir.func dso_local @_Z21fold_interval_queriesb(
// ON-NOT: 4findE
// ON-NOT: 5rfindE
// ON-NOT: 13find_first_ofE
// ON-NOT: 12find_last_ofE
// ON-NOT: 17find_first_not_ofE
// ON-NOT: 16find_last_not_ofE
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z21fold_interval_queriesb(
// OFF: 4findEPKcm
size_t fold_interval_queries(bool c) {
  std::string s = c ? std::string("ab") : std::string("xyz");
  size_t r = 0;
  r += (s.find("abcd", 0) == std::string::npos);
  r += (s.find("ab", 2) == std::string::npos);
  r += (s.find('x', 3) == std::string::npos);
  r += (s.rfind("abcd") == std::string::npos);
  r += s.find("", 2);
  r += (s.find_first_of("") == std::string::npos);
  r += (s.find_last_of("") == std::string::npos);
  r += s.find_first_not_of("", 1);
  r += s.find_last_not_of("", 1);
  return r;
}

// 2. Positive: exact known non-empty size (`size = [3, 3]`, unknown contents):
//    `rfind("", npos) == 3`, `find_last_not_of("", npos) == 2`.
// ON-LABEL: cir.func dso_local @_Z19fold_exact_len_tailb(
// ON-NOT: 5rfindE
// ON-NOT: 16find_last_not_ofE
// ON: cir.return
size_t fold_exact_len_tail(bool c) {
  std::string s = c ? std::string("abc") : std::string("xyz");
  return s.rfind("") + s.find_last_not_of("");
}

// 3. Negative: potentially matching search (`size = [2, 3]`, `find("ab", 1)`)
//    and dynamic `const char *p` stay unfolded!
// ON-LABEL: cir.func dso_local @_Z20keep_ambiguous_findsbbPKc(
// ON: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4findEPKcm(
// ON: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4findEPKcm(
// ON: cir.return
size_t keep_ambiguous_finds(bool c, bool d, const char *p) {
  std::string s = c ? std::string("ab") : std::string("xyz");
  size_t a = s.find("ab", 1);
  size_t b = d ? s.find(p, 0) : 0;
  return a + b;
}
