// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `-cir-libcxx-redundant-checks` eliminates redundant `pos <= src.size()`
// checks on `std::basic_string::assign(const basic_string &src, pos, n)` and
// `std::basic_string::append(const basic_string &src, pos, n)` for both
// libc++-style inline `if (__pos > __sz) __throw_out_of_range()` and
// libstdc++-style `__str._M_check(__pos, msg)`, while preserving checks when
// unguarded, guarded on the wrong string (`dst` instead of `src`), or called
// twice in a row (self-alias safety).

using size_t = __SIZE_TYPE__;

namespace std {
[[noreturn]] void __throw_out_of_range_fmt(const char *, ...);
[[noreturn]] void __throw_out_of_range(const char *);

template <class C> struct char_traits {};
template <class T> struct allocator {};

inline namespace __1 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  C *__data_;
  size_t __size_;
  size_t __cap_;

  [[noreturn]] void __throw_out_of_range() const {
    std::__throw_out_of_range("basic_string");
  }

public:
  static constexpr size_t npos = ~size_t(0);
  size_t size() const noexcept { return __size_; }
  const C *data() const noexcept { return __data_; }
  basic_string &assign(const C *s, size_t n);
  basic_string &append(const C *s, size_t n);

  basic_string &assign(const basic_string &src, size_t pos, size_t n = npos) {
    size_t sz = src.size();
    if (pos > sz)
      __throw_out_of_range();
    size_t rlen = sz - pos;
    if (n < rlen)
      rlen = n;
    return assign(src.data() + pos, rlen);
  }

  basic_string &append(const basic_string &src, size_t pos, size_t n = npos) {
    size_t sz = src.size();
    if (pos > sz)
      __throw_out_of_range();
    size_t rlen = sz - pos;
    if (n < rlen)
      rlen = n;
    return append(src.data() + pos, rlen);
  }
};
using string = basic_string<char>;
} // namespace __1

inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  C *_M_p;
  size_t _M_len;

  const C *_M_data() const noexcept { return _M_p; }
  size_t _M_check(size_t pos, const char *s) const {
    if (pos > size())
      std::__throw_out_of_range_fmt("%s: %zu > %zu", s, pos, size());
    return pos;
  }
  size_t _M_limit(size_t pos, size_t off) const noexcept {
    size_t rem = size() - pos;
    return off < rem ? off : rem;
  }
  basic_string &_M_append(const C *s, size_t n);
  basic_string &_M_replace(size_t pos, size_t len1, const C *s, size_t len2);

public:
  static constexpr size_t npos = ~size_t(0);
  size_t size() const noexcept { return _M_len; }

  basic_string &assign(const basic_string &src, size_t pos, size_t n = npos) {
    return _M_replace(0, size(), src._M_data() + src._M_check(pos, "assign"),
                      src._M_limit(pos, n));
  }

  basic_string &append(const basic_string &src, size_t pos, size_t n = npos) {
    return _M_append(src._M_data() + src._M_check(pos, "append"),
                     src._M_limit(pos, n));
  }
};
using gstring = basic_string<char>;
} // namespace __cxx11
} // namespace std

// 1. Positive (libc++): `if (pos <= src.size())` guards `assign` & `append`
//    and `pos == 0` needs no guard!
// ON-LABEL: cir.func dso_local @_Z18pos_libcxx_guarded
// ON: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE6assignERKS4_mm.nochk
// ON-LABEL: cir.func dso_local @_Z17pos_libcxx_append
// ON: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE6appendERKS4_mm.nochk
// ON-LABEL: cir.func dso_local @_Z15pos_libcxx_zero
// ON: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE6assignERKS4_mm.nochk
// ON: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE6appendERKS4_mm.nochk
void pos_libcxx_guarded(std::string &dst, const std::string &src, size_t pos,
                        size_t n) {
  if (pos <= src.size())
    dst.assign(src, pos, n);
}

void pos_libcxx_append(std::string &dst, const std::string &src, size_t pos,
                       size_t n) {
  if (pos <= src.size())
    dst.append(src, pos, n);
}

void pos_libcxx_zero(std::string &dst, const std::string &src, size_t n) {
  dst.assign(src, 0, n);
  dst.append(src, 0, n);
}

// 2. Positive (libstdc++): `if (pos <= src.size())` and `pos == 0`.
// ON-LABEL: cir.func dso_local @_Z18pos_glibcxx_assign
// ON: cir.call @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6assignERKS4_mm.nochk
// ON-LABEL: cir.func dso_local @_Z18pos_glibcxx_append
// ON: cir.call @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE6appendERKS4_mm.nochk
void pos_glibcxx_assign(std::gstring &dst, const std::gstring &src, size_t pos,
                        size_t n) {
  if (pos <= src.size())
    dst.assign(src, pos, n);
}

void pos_glibcxx_append(std::gstring &dst, const std::gstring &src, size_t pos,
                        size_t n) {
  if (pos <= src.size())
    dst.append(src, pos, n);
}

// 3. Negative: guard on `dst.size()` instead of `src.size()` MUST NOT elide!
// ON-LABEL: cir.func dso_local @_Z17neg_wrong_obj_src
// ON: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE6assignERKS4_mm(
// ON-NOT: .nochk
void neg_wrong_obj_src(std::string &dst, const std::string &src, size_t pos,
                       size_t n) {
  if (pos <= dst.size())
    dst.assign(src, pos, n);
}

// 4. Negative: second consecutive `assign` under one guard MUST NOT elide
//    (`&dst == &src` self-alias can shrink `src` on the first call!).
// ON-LABEL: cir.func dso_local @_Z18neg_second_aliased
// ON: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE6assignERKS4_mm.nochk
// ON: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEE6assignERKS4_mm(
void neg_second_aliased(std::string &dst, const std::string &src, size_t pos,
                        size_t n) {
  if (pos <= src.size()) {
    dst.assign(src, pos, n);
    dst.assign(src, pos, n);
  }
}

// OFF-NOT: .nochk
