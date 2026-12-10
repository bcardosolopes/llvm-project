// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -DTEST_LIBCXX -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=LCXX
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -DTEST_LIBSTDCXX -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=GLIB
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -DTEST_LIBCXX -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `LibcxxRedundantChecks` elides redundant `pos <= size()` checks on
// `basic_string::insert` (fill, ptr+len, C-string, string) and
// `basic_string::replace` (fill, ptr+len, C-string, string) across both
// `libc++` direct checks and GNU `libstdc++` `_M_check` / delegating wrappers,
// while keeping unguarded calls, `pos` mutations, and two-position overloads
// checked.

#ifdef TEST_LIBCXX
namespace std {
inline namespace __1 {
using size_t = __SIZE_TYPE__;
template <class T> struct char_traits {
  static size_t length(const T *s);
};
template <class T> struct allocator {};
template <class CharT, class Traits = char_traits<CharT>,
          class Alloc = allocator<CharT>>
class basic_string {
  CharT *__p_;
  size_t __sz_, __cap_;
  [[noreturn]] void __throw_out_of_range() const;

public:
  const CharT *data() const noexcept { return __p_; }
  size_t size() const noexcept { return __sz_; }
  void __insert_fill_impl(size_t pos, size_t n, CharT c);
  void __replace_fill_impl(size_t pos, size_t n1, size_t n2, CharT c);
  void __replace_ptr_impl(size_t pos, size_t n1, const CharT *s, size_t n2);
  basic_string &insert(size_t pos, size_t n, CharT c) {
    size_t sz = size();
    if (pos > sz)
      __throw_out_of_range();
    __insert_fill_impl(pos, n, c);
    return *this;
  }
  basic_string &replace(size_t pos, size_t n1, size_t n2, CharT c) {
    size_t sz = size();
    if (pos > sz)
      __throw_out_of_range();
    __replace_fill_impl(pos, n1, n2, c);
    return *this;
  }
  basic_string &insert(size_t pos, const CharT *s, size_t n) {
    size_t sz = size();
    if (pos > sz)
      __throw_out_of_range();
    __insert_fill_impl(pos, n, s[0]);
    return *this;
  }
  basic_string &insert(size_t pos, const CharT *s) {
    return insert(pos, s, Traits::length(s));
  }
  basic_string &insert(size_t pos, const basic_string &str) {
    return insert(pos, str.data(), str.size());
  }
  basic_string &replace(size_t pos, size_t n1, const CharT *s, size_t n2) {
    size_t sz = size();
    if (pos > sz)
      __throw_out_of_range();
    __replace_ptr_impl(pos, n1, s, n2);
    return *this;
  }
  basic_string &replace(size_t pos, size_t n1, const CharT *s) {
    return replace(pos, n1, s, Traits::length(s));
  }
  basic_string &replace(size_t pos, size_t n1, const basic_string &str) {
    return replace(pos, n1, str.data(), str.size());
  }
  basic_string &replace(size_t pos1, size_t n1, const basic_string &str,
                        size_t pos2, size_t n2) {
    if (pos2 > str.size())
      __throw_out_of_range();
    return replace(pos1, n1, str.data() + pos2, n2);
  }
  basic_string &erase(size_t pos, size_t n) {
    size_t saved = 0;
    for (int i = 0; i < 2; ++i) {
      if (i == 1) {
        if (pos > saved)
          __throw_out_of_range();
      } else {
        __sz_ = 5;
        saved = size();
        __sz_ = 10;
      }
    }
    __insert_fill_impl(pos, n, 'z');
    return *this;
  }
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Positive: guarded `pos <= s.size()` elides `insert(pos, n, c)` & `replace`.
// LCXX-LABEL: cir.func dso_local @_Z19pos_lcxx_ins_rep_okRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEmm(
// LCXX: 6insertEmm{{.*}}.nochk
// LCXX: 7replaceEmmm{{.*}}.nochk
// OFF-LABEL: cir.func dso_local @_Z19pos_lcxx_ins_rep_okRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEmm(
// OFF-NOT: .nochk
void pos_lcxx_ins_rep_ok(std::string &s, std::size_t pos, std::size_t n) {
  if (pos <= s.size())
    s.insert(pos, n, 'a');
  if (pos <= s.size())
    s.replace(pos, 1, n, 'b');
}

// 2. Negative: unguarded `insert`/`replace` stay checked!
// LCXX-LABEL: cir.func dso_local @_Z21neg_lcxx_unguarded_irRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEmm(
// LCXX-NOT: .nochk
void neg_lcxx_unguarded_ir(std::string &s, std::size_t pos, std::size_t n) {
  s.insert(pos, n, 'a');
  s.replace(pos, 1, n, 'b');
}

// 3. Positive: ptr+len, C-string, and string `insert`/`replace` overloads
//    all redirect to `.nochk` when guarded by `pos <= s.size()`!
// LCXX-LABEL: cir.func dso_local @_Z20pos_lcxx_ins_ptr_argRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEPKcmm(
// LCXX: 6insertEmPKcm.nochk
// LCXX: 6insertEmPKc.nochk
// LCXX: 7replaceEmmPKcm.nochk
// LCXX: 7replaceEmmPKc.nochk
void pos_lcxx_ins_ptr_arg(std::string &s, const char *p, std::size_t pos,
                          std::size_t n) {
  if (pos <= s.size())
    s.insert(pos, p, n);
  if (pos <= s.size())
    s.insert(pos, p);
  if (pos <= s.size())
    s.replace(pos, 1, p, n);
  if (pos <= s.size())
    s.replace(pos, 1, p);
}

// LCXX-LABEL: cir.func dso_local @_Z20pos_lcxx_ins_rep_strRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEERKS5_m(
// LCXX: 6insertEmRKS5_.nochk
// LCXX: 7replaceEmmRKS5_.nochk
void pos_lcxx_ins_rep_str(std::string &s, const std::string &o,
                          std::size_t pos) {
  if (pos <= s.size())
    s.insert(pos, o);
  if (pos <= s.size())
    s.replace(pos, 1, o);
}

// 3b. Negative: 5-arg `replace(pos1, n1, other, pos2, n2)` checks `pos2` too ->
//     stays checked!
// LCXX-LABEL: cir.func dso_local @_Z20neg_lcxx_rep_two_posRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEERKS5_mm(
// LCXX-NOT: .nochk
void neg_lcxx_rep_two_pos(std::string &s, const std::string &o,
                          std::size_t p1, std::size_t p2) {
  if (p1 <= s.size())
    s.replace(p1, 1, o, p2, 2);
}

// 3c. Negative: non-dominating sibling-branch/loop store to local `saved` slot
//     inside `erase` MUST NOT be resolved by `getLoadedLocalSlotValue`!
// LCXX-LABEL: cir.func dso_local @_Z23neg_lcxx_nondom_loop_stRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEmm(
// LCXX-NOT: .nochk
void neg_lcxx_nondom_loop_st(std::string &s, std::size_t pos, std::size_t n) {
  if (pos <= s.size())
    s.erase(pos, n);
}

// 4. Negative: second `replace` after mutating `insert` without re-checking
//    `pos <= s.size()` stays checked (in case `replace` shrank `s`)!
// LCXX-LABEL: cir.func dso_local @_Z20neg_lcxx_rep_shrinksRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEmm(
// LCXX: 7replaceEmmm{{.*}}.nochk
// LCXX: 6insertEmm{{.*}}(
// LCXX-NOT: 6insertEmm{{.*}}.nochk
void neg_lcxx_rep_shrinks(std::string &s, std::size_t pos, std::size_t n) {
  if (pos <= s.size()) {
    s.replace(pos, n, 0, 'x');
    s.insert(pos, 1, 'y');
  }
}
#endif

#ifdef TEST_LIBSTDCXX
namespace std {
using size_t = __SIZE_TYPE__;
[[noreturn]] void __throw_out_of_range_fmt(const char *, ...);
template <class T> struct char_traits {
  static size_t length(const T *s);
};
template <class T> struct allocator {};
inline namespace __cxx11 {
template <class CharT, class Traits = char_traits<CharT>,
          class Alloc = allocator<CharT>>
class basic_string {
  CharT *_M_p;
  size_t _M_string_length;
  size_t _M_cap;
  size_t _M_check(size_t __pos, const char *__s) const {
    if (__pos > this->size())
      std::__throw_out_of_range_fmt(__s, __pos, this->size());
    return __pos;
  }
  size_t _M_limit(size_t __pos, size_t __off) const noexcept {
    bool __testoff = __off < this->size() - __pos;
    return __testoff ? __off : this->size() - __pos;
  }
  basic_string &_M_replace_aux(size_t __pos1, size_t __n1, size_t __n2,
                               CharT __c);
  basic_string &_M_replace(size_t __pos1, size_t __n1, const CharT *__s,
                           size_t __n2);
  CharT *_M_data() const noexcept { return _M_p; }

public:
  const CharT *data() const noexcept { return _M_p; }
  size_t size() const noexcept { return _M_string_length; }
  basic_string &insert(size_t __pos, size_t __n, CharT __c) {
    return _M_replace_aux(_M_check(__pos, "basic_string::insert"), 0, __n, __c);
  }
  basic_string &replace(size_t __pos, size_t __n1, size_t __n2, CharT __c) {
    return _M_replace_aux(_M_check(__pos, "basic_string::replace"),
                          _M_limit(__pos, __n1), __n2, __c);
  }
  basic_string &replace(size_t __pos, size_t __n1, const CharT *__s,
                        size_t __n2) {
    return _M_replace(_M_check(__pos, "basic_string::replace"),
                      _M_limit(__pos, __n1), __s, __n2);
  }
  basic_string &replace(size_t __pos, size_t __n1, const CharT *__s) {
    return this->replace(__pos, __n1, __s, Traits::length(__s));
  }
  basic_string &replace(size_t __pos, size_t __n1, const basic_string &__str) {
    return this->replace(__pos, __n1, __str._M_data(), __str.size());
  }
  basic_string &insert(size_t __pos, const CharT *__s, size_t __n) {
    return this->replace(__pos, 0, __s, __n);
  }
  basic_string &insert(size_t __pos, const CharT *__s) {
    return this->replace(__pos, 0, __s, Traits::length(__s));
  }
  basic_string &insert(size_t __pos, const basic_string &__str) {
    return this->insert(__pos, __str.data(), __str.size());
  }
};
} // namespace __cxx11
using string = __cxx11::basic_string<char>;
} // namespace std

// GLIB-LABEL: cir.func dso_local @_Z19pos_glib_ins_rep_okRNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm(
// GLIB: 6insertEmm{{.*}}.nochk
// GLIB: 7replaceEmmm{{.*}}.nochk
void pos_glib_ins_rep_ok(std::string &s, std::size_t pos, std::size_t n) {
  if (pos <= s.size())
    s.insert(pos, n, 'a');
  if (pos <= s.size())
    s.replace(pos, 1, n, 'b');
}

// GLIB-LABEL: cir.func dso_local @_Z20pos_glib_ins_rep_ptrRNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEPKcRKS4_mm(
// GLIB: 6insertEmPKcm.nochk
// GLIB: 6insertEmPKc.nochk
// GLIB: 6insertEmRKS4_.nochk
// GLIB: 7replaceEmmPKcm.nochk
// GLIB: 7replaceEmmPKc.nochk
// GLIB: 7replaceEmmRKS4_.nochk
void pos_glib_ins_rep_ptr(std::string &s, const char *p, const std::string &o,
                          std::size_t pos, std::size_t n) {
  if (pos <= s.size())
    s.insert(pos, p, n);
  if (pos <= s.size())
    s.insert(pos, p);
  if (pos <= s.size())
    s.insert(pos, o);
  if (pos <= s.size())
    s.replace(pos, 1, p, n);
  if (pos <= s.size())
    s.replace(pos, 1, p);
  if (pos <= s.size())
    s.replace(pos, 1, o);
}

// GLIB-LABEL: cir.func dso_local @_Z21neg_glib_unguarded_irRNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEmm(
// GLIB-NOT: .nochk
void neg_glib_unguarded_ir(std::string &s, std::size_t pos, std::size_t n) {
  s.insert(pos, n, 'a');
  s.replace(pos, 1, n, 'b');
}
#endif
