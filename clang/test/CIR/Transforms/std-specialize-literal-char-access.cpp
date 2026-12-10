// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `StdSpecialize::makeLiteralStringKind` folds loads of `const`
// `front()`, `back()`, `operator[](const_idx)` (including `idx == size()` NUL),
// and in-bounds `at(const_idx)` inside literal-specialized clones, while
// leaving out-of-bounds `at(size())`, empty `front()`/`back()`, non-const
// `operator[]`, and address-taken `operator[]` calls intact.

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
  enum { __min_cap = 23 };

public:
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  const C &front() const noexcept;
  const C &back() const noexcept;
  const C &operator[](size_t i) const noexcept;
  C &operator[](size_t i) noexcept;
  const C &at(size_t i) const;
  const C *data() const noexcept;
  C *data() noexcept;
  const C *c_str() const noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Positive: `front()`, `back()`, `operator[](0)`, `operator[](4)` (NUL),
//    and in-bounds `at(2)` all fold to constants and disappear in `.spec.`.
__attribute__((noinline)) static int inspect_chars(const std::string &s) {
  return (int)s.front() + (int)s.back() + (int)s[1] + (int)s[4] + (int)s.at(2);
}

// 2. Positive high-bit byte `'\x80'` (signed char = -128).
__attribute__((noinline)) static int inspect_highbit(const std::string &s) {
  return (int)s[0];
}

// 3. Negative 1: `at(4)` on 4-char `"mars"` is out of bounds -> MUST keep `at`!
__attribute__((noinline)) static int inspect_at_oob(const std::string &s) {
  return (int)s.at(4);
}

// 4. Negative 2: non-const `s[0] = 'X'` MUST keep `operator[]`!
__attribute__((noinline)) static void mutate_char(std::string &s) {
  s[0] = 'X';
}

// 5. Negative 3: address comparison `&s[0] == &s[1]` MUST keep `operator[]`!
__attribute__((noinline)) static bool addr_cmp(const std::string &s) {
  return &s[0] == &s[1];
}

// 6. Negative 4: empty string `front()` MUST stay unfolded!
__attribute__((noinline)) static int empty_front(const std::string &s) {
  return (int)s.front();
}

// 7. Positive `const` `data()` & `c_str()` direct and indexed loads (incl. NUL).
__attribute__((noinline)) static int inspect_data_cstr(const std::string &s) {
  return (int)(*s.data()) + (int)s.data()[2] + (int)s.c_str()[0] +
         (int)s.c_str()[4];
}

// 8. Negative 5: non-const `s.data()[0] = 'X'` MUST keep `data()`!
__attribute__((noinline)) static void mutate_data(std::string &s) {
  s.data()[0] = 'X';
}

// 9. Negative 6: OOB `s.c_str()[9]` MUST keep `c_str()`!
__attribute__((noinline)) static int oob_cstr(const std::string &s) {
  return (int)s.c_str()[9];
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL13inspect_charsRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
// ON-NOT: 5frontEv
// ON-NOT: 4backEv
// ON-NOT: ixEm
// ON-NOT: 2atEm
// ON: cir.return
//
// ON-LABEL: cir.func no_inline internal private dso_local @_ZL15inspect_highbitRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
// ON-NOT: ixEm
// ON: cir.const #cir.int<-128> : !s32i
// ON: cir.return
//
// ON-LABEL: cir.func dso_local @_Z13call_pos_charv()
// ON: cir.call @_ZL13inspect_charsRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
// OFF-LABEL: cir.func dso_local @_Z13call_pos_charv()
// OFF: cir.call @_ZL13inspect_charsRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
int call_pos_char() {
  std::string s("mars");
  std::string h("\x80");
  return inspect_chars(s) + inspect_highbit(h);
}

// ON-LABEL: cir.func dso_local @_Z11call_at_oobv()
// ON: cir.call @_ZL14inspect_at_oobRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
int call_at_oob() {
  std::string s("mars");
  return inspect_at_oob(s);
}

// ON-LABEL: cir.func dso_local @_Z11call_mutatev()
// ON: cir.call @_ZL11mutate_charRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
void call_mutate() {
  std::string s("mars");
  mutate_char(s);
}

// ON-LABEL: cir.func dso_local @_Z13call_addr_cmpv()
// ON: cir.call @_ZL8addr_cmpRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
bool call_addr_cmp() {
  std::string s("mars");
  return addr_cmp(s);
}

// ON-LABEL: cir.func dso_local @_Z16call_empty_frontv()
// ON: cir.call @_ZL11empty_frontRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
int call_empty_front() {
  std::string s("");
  return empty_front(s);
}

// ON-LABEL: cir.func no_inline internal private dso_local @_ZL17inspect_data_cstrRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
// ON-NOT: 4dataEv
// ON-NOT: 5c_strEv
// ON: cir.return
//
// ON-LABEL: cir.func dso_local @_Z14call_data_cstrv()
// ON: cir.call @_ZL17inspect_data_cstrRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
int call_data_cstr() {
  std::string s("mars");
  return inspect_data_cstr(s);
}

// ON-LABEL: cir.func dso_local @_Z16call_mutate_datav()
// ON: cir.call @_ZL11mutate_dataRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
void call_mutate_data() {
  std::string s("mars");
  mutate_data(s);
}

// ON-LABEL: cir.func dso_local @_Z13call_oob_cstrv()
// ON: cir.call @_ZL8oob_cstrRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
int call_oob_cstr() {
  std::string s("mars");
  return oob_cstr(s);
}
