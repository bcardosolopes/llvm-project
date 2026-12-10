// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.gcc.cir
// RUN: FileCheck --input-file=%t.gcc.cir --check-prefix=GCC %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -DLIBCXX_MODE -emit-cir \
// RUN:   -mllvm -cir-libcxx-redundant-checks %s -o %t.libcxx.cir
// RUN: FileCheck --input-file=%t.libcxx.cir --check-prefix=LIBCXX %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `LibcxxRedundantChecks` eliminates proven `std::basic_string`
// `substr(pos, n)` and `erase(pos, n)` `out_of_range` throw checks:
// - libstdc++ SSO `std::__cxx11::basic_string`: eliminates `_M_check` in
//   `erase(pos, n)` and eliminates BOTH `_M_check` calls in `substr(pos, n)`
//   and its inline substring constructor;
// - libc++ `std::__1::basic_string`: eliminates `if (__pos > size())` throw in
//   `erase(pos, n)`;
// - keeps unguarded, wrong-polarity, mutated, and second-call-after-`substr` /
//   `erase` sites checked (`substr` allocates via replaceable `::operator new`
//   and `erase` mutates `size()`).

using size_t = __SIZE_TYPE__;

namespace std {
template <class C> struct char_traits {};
template <class T> struct allocator {};
[[noreturn]] void __throw_out_of_range_fmt(const char *, ...);

#ifndef LIBCXX_MODE
inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  C *_M_p;
  size_t _M_len;

  size_t _M_check(size_t __pos, const char *__s) const {
    if (__pos > this->size())
      std::__throw_out_of_range_fmt("%s: %zu > %zu", __s, __pos, this->size());
    return __pos;
  }
  size_t _M_limit(size_t __pos, size_t __n) const noexcept {
    size_t __off = size() - __pos;
    return __n < __off ? __n : __off;
  }
  void _M_set_length(size_t __n) noexcept { _M_len = __n; }
  void _M_erase(size_t __pos, size_t __n);
  void _M_construct(const C *__a, const C *__b);

public:
  basic_string() noexcept : _M_p(nullptr), _M_len(0) {}
  basic_string(const basic_string &__str, size_t __pos, size_t __n)
      : _M_p(nullptr), _M_len(0) {
    const C *__start = __str._M_p + __str._M_check(__pos, "basic_string");
    _M_construct(__start, __start + __str._M_limit(__pos, __n));
  }
  size_t size() const noexcept { return _M_len; }
  basic_string substr(size_t __pos, size_t __n) const {
    return basic_string(*this, _M_check(__pos, "basic_string::substr"), __n);
  }
  basic_string &erase(size_t __pos, size_t __n) {
    _M_check(__pos, "basic_string::erase");
    if (__n == ~size_t(0))
      this->_M_set_length(__pos);
    else if (__n != 0)
      this->_M_erase(__pos, _M_limit(__pos, __n));
    return *this;
  }
};
} // namespace __cxx11
#else
inline namespace __1 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  C *__p_;
  size_t __len_;

  [[noreturn]] void __throw_out_of_range() const;
  void __erase_to_end(size_t __pos) noexcept { __len_ = __pos; }
  void __erase_external_with_move(size_t __pos, size_t __n);

public:
  size_t size() const noexcept { return __len_; }
  basic_string &erase(size_t __pos, size_t __n) {
    if (__pos > size())
      __throw_out_of_range();
    if (__n == ~size_t(0))
      __erase_to_end(__pos);
    else
      __erase_external_with_move(__pos, __n);
    return *this;
  }
};
} // namespace __1
#endif
using string = basic_string<char>;
} // namespace std

extern void mutate(std::string &);

// 1. Positive: `pos <= s.size()` proves `erase(pos, n)` on both libstdc++ and libc++.
// GCC-LABEL: cir.func {{.*}}@_Z12pos_erase_leRNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm
// GCC: cir.call @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE5eraseEmm.nochk(
// GCC-LABEL: cir.func internal private @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE5eraseEmm.nochk(
// GCC-NOT: 8_M_check
// GCC: cir.return
// LIBCXX-LABEL: cir.func {{.*}}@_Z12pos_erase_leRNSt3__112basic_stringIcSt11char_traitsIcESaIcEEEmm
// LIBCXX: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE5eraseEmm.nochk(
// LIBCXX-LABEL: cir.func internal private @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE5eraseEmm.nochk(
// LIBCXX-NOT: __throw_out_of_range
// LIBCXX: cir.return
// OFF-LABEL: cir.func {{.*}}@_Z12pos_erase_leRNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm
// OFF: cir.call @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE5eraseEmm(
void pos_erase_le(std::string &s, size_t pos, size_t n) {
  if (pos <= s.size())
    s.erase(pos, n);
}

// 2. Negative: unguarded, wrong-polarity, mutated, and second `erase` stay checked.
// GCC-LABEL: cir.func {{.*}}@_Z15neg_erase_casesRNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm
// GCC: cir.call @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE5eraseEmm(
// GCC: cir.call @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE5eraseEmm.nochk(
// GCC: cir.call @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE5eraseEmm(
// LIBCXX-LABEL: cir.func {{.*}}@_Z15neg_erase_casesRNSt3__112basic_stringIcSt11char_traitsIcESaIcEEEmm
// LIBCXX: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE5eraseEmm(
// LIBCXX: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE5eraseEmm.nochk(
// LIBCXX: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE5eraseEmm(
void neg_erase_cases(std::string &s, size_t pos, size_t n) {
  if (pos > s.size())
    s.erase(pos, n);
  if (pos <= s.size()) {
    s.erase(pos, 1);
    s.erase(pos, 1);
  }
}

#ifndef LIBCXX_MODE
// 3. Positive: libstdc++ `substr(pos, n)` under `pos <= s.size()` eliminates
//    BOTH `_M_check` calls (in `substr.nochk` AND in substring ctor `.nochk`).
// GCC-LABEL: cir.func {{.*}}@_Z13pos_substr_leRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm
// GCC: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6substrEmm.nochk(
// GCC-LABEL: cir.func internal private @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC2ERKS4_mm.nochk(
// GCC-NOT: 8_M_check
// GCC: cir.return
// GCC-LABEL: cir.func internal private @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC1ERKS4_mm.nochk(
// GCC: cir.call @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC2ERKS4_mm.nochk(
// GCC-LABEL: cir.func internal private @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6substrEmm.nochk(
// GCC-NOT: 8_M_check
// GCC: cir.call @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEC1ERKS4_mm.nochk(
// GCC: cir.return
// OFF-LABEL: cir.func {{.*}}@_Z13pos_substr_leRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm
// OFF: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6substrEmm(
std::string pos_substr_le(const std::string &s, size_t pos, size_t n) {
  if (pos <= s.size())
    return s.substr(pos, n);
  return std::string();
}

// 4. Negative: second `substr` after a first `substr` stays checked (replaceable
//    `::operator new` inside the first `substr` can mutate `s`), as does
//    unguarded `substr`.
// GCC-LABEL: cir.func {{.*}}@_Z16neg_substr_casesRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm
// GCC: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6substrEmm.nochk(
// GCC: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6substrEmm(
// GCC: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6substrEmm(
std::string neg_substr_cases(const std::string &s, size_t pos, size_t n) {
  if (pos <= s.size()) {
    std::string a = s.substr(pos, n);
    std::string b = s.substr(pos, n);
    return b;
  }
  return s.substr(pos, n);
}

// 5. Negative: custom allocator `basic_string<char, char_traits<char>, EvilAlloc>`
//    runs `EvilAlloc()` inside the substring ctor before `_M_check`, so `substr`
//    must stay checked (never `.nochk`).
template <class T> struct EvilAlloc {
  EvilAlloc();
};
using EvilString =
    std::basic_string<char, std::char_traits<char>, EvilAlloc<char>>;

// GCC-LABEL: cir.func {{.*}}@_Z23neg_substr_custom_allocRKNSt7__cxx1112basic_stringIcSt11char_traitsIcE9EvilAllocIcEEEmm
// GCC: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcE9EvilAllocIcEE6substrEmm(
// GCC-NOT: .nochk
// GCC: cir.return
EvilString neg_substr_custom_alloc(const EvilString &s, size_t pos, size_t n) {
  if (pos <= s.size())
    return s.substr(pos, n);
  return EvilString();
}
#endif
