// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple armv7-unknown-linux-androideabi -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers %s -o %t.a32.cir
// RUN: FileCheck %s --check-prefix=A32 --input-file=%t.a32.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies:
// 1. Folding `find_first_of`, `find_first_not_of`, `find_last_of`, and
//    `find_last_not_of` (`char`, `const char *`, 3-arg `(cstr, pos, count)`,
//    and tracked `const basic_string &`) plus `find`/`rfind` with tracked
//    `const basic_string &` and 3-arg `(cstr, pos, count)` on audited
//    `basic_string<char>`, emitting exact 32/64-bit `npos`.
// 2. Eliding no-op `resize(n)` when exact `size == n` (`Action::DeleteNoopResize`)
//    while preserving changing `resize(n != size)`, exposed-buffer string
//    `resize`, and runtime/inexact sizes.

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
  static constexpr size_t npos = static_cast<size_t>(-1);
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  void resize(size_t n) noexcept;
  void resize(size_t n, C c) noexcept;
  C *data() noexcept;
  size_t find(const basic_string &s, size_t pos = 0) const noexcept;
  size_t find(const C *s, size_t pos, size_t count) const noexcept;
  size_t find_first_of(const C *s, size_t pos = 0) const noexcept;
  size_t find_first_of(const basic_string &s, size_t pos = 0) const noexcept;
  size_t find_first_of(C c, size_t pos = 0) const noexcept;
  size_t find_first_not_of(const C *s, size_t pos = 0) const noexcept;
  size_t find_last_of(const C *s, size_t pos = npos) const noexcept;
  size_t find_last_of(C c, size_t pos = npos) const noexcept;
  size_t find_last_not_of(const C *s, size_t pos = npos) const noexcept;
};
using string = basic_string<char>;

template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_, *__end_, *__cap_;
public:
  explicit vector(size_t n);
  ~vector();
  void resize(size_t n) noexcept;
};
} // namespace __1
} // namespace std

// 1. Positive: all 4 character-set search methods + `const string &` + 3-arg
//    `(cstr, pos, count)` + target-width 32/64-bit `npos`!
// CIR-LABEL: cir.func dso_local @_Z19pos_find_first_lastv
// CIR-NOT: 13find_first_of
// CIR-NOT: 17find_first_not_of
// CIR-NOT: 12find_last_of
// CIR-NOT: 16find_last_not_of
// CIR-NOT: 4find
// CIR: cir.const #cir.int<18446744073709551615> : !u64i
// CIR: cir.return
// A32-LABEL: cir.func dso_local @_Z19pos_find_first_lastv
// A32-NOT: 13find_first_of
// A32-NOT: 12find_last_of
// A32: cir.const #cir.int<4294967295> : !u32i
// A32: cir.return
size_t pos_find_first_last() {
  std::string s("  /a/b/c  ");
  std::string sep("/");
  size_t a = s.find_first_not_of(" ");      // 2
  size_t b = s.find_last_not_of(" ");       // 7
  size_t c = s.find_first_of(sep);          // 2
  size_t d = s.find_last_of('/');           // 6
  size_t e = s.find("a/bZZ", 0, 3);         // 3 (prefix "a/b")
  size_t f = s.find(sep, 3);                // 4
  size_t miss = s.find_first_of("xyz");     // npos!
  return a + b + c + d + e + f + (miss == std::string::npos ? 1 : 0);
}

// 2. Positive: no-op `resize(n == exact size)` elided on audited string & vector!
// CIR-LABEL: cir.func dso_local @_Z15pos_noop_resizev
// CIR-NOT: 6resize
// CIR: cir.return
void pos_noop_resize() {
  std::string s("abc");
  s.resize(3);
  s.resize(3, 'x');
  std::vector<int> v(8);
  v.resize(8);
}

// 3. NEGATIVE: changing `resize(n != size)`, exposed-buffer string `resize`,
//    and `count > lit.size()` in 3-arg `find` MUST NOT fold/elide!
// CIR-LABEL: cir.func dso_local @_Z14neg_keep_callsbm
// CIR: 6resize
// CIR: 6resize
// CIR: 4find
// CIR: cir.return
size_t neg_keep_calls(bool cond, size_t rt_n) {
  std::string s("abc");
  s.resize(5);
  std::string exp("abc");
  char *p = exp.data();
  *p = 'z';
  exp.resize(3);
  std::string t("hello");
  return t.find("hi", 0, 5) + rt_n + (cond ? 1 : 0);
}

// OFF-LABEL: cir.func dso_local @_Z15pos_noop_resizev
// OFF: 6resize
