// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `LibcxxRedundantChecks` eliminates redundant `pos1 > size()` checks
// on 3-arg and 4-arg `std::basic_string::compare(pos1, n1, ...)`:
// - direct 4-arg `compare(pos1, n1, const C *, size_type)` (`SlicePos`),
// - 3-arg wrapper `compare(pos1, n1, const basic_string &)` delegating to 4-arg,
// - 3-arg wrapper `compare(pos1, n1, const basic_string_view &)` delegating to
//   `basic_string_view::substr(pos1, n1)` (libstdc++ pattern),
// - proved by branch guard (`pos <= s.size()`) and by `ContainerDataFlow`
//   `SizeInterval` (`std::string("abcdef")`, `pos = 2`),
// while keeping unguarded calls, 5-arg `(pos1, n1, str, pos2, n2)`, and
// hardened wrappers with a direct `_LIBCPP_ASSERT_NON_NULL` trap untouched.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {
  static int compare(const C *a, const C *b, size_t n);
};
template <class T> struct allocator {};

[[noreturn]] void __throw_out_of_range(const char *);

template <class C, class Traits = char_traits<C>> class basic_string_view {
  const C *__data_;
  size_t __size_;

public:
  basic_string_view(const C *p, size_t n) noexcept : __data_(p), __size_(n) {}
  size_t size() const noexcept { return __size_; }
  const C *data() const noexcept { return __data_; }

  __attribute__((noinline)) basic_string_view substr(size_t pos,
                                                     size_t n) const {
    if (pos > __size_)
      __throw_out_of_range("basic_string_view::substr");
    size_t rlen = n < (__size_ - pos) ? n : (__size_ - pos);
    return basic_string_view(__data_ + pos, rlen);
  }

  __attribute__((noinline)) int compare(basic_string_view rhs) const noexcept {
    size_t n = __size_ < rhs.__size_ ? __size_ : rhs.__size_;
    int r = Traits::compare(__data_, rhs.__data_, n);
    if (r != 0)
      return r;
    return __size_ < rhs.__size_ ? -1 : (__size_ > rhs.__size_ ? 1 : 0);
  }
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
  bool __is_long() const noexcept { return (__s.__size_ & 1) != 0; }

public:
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  size_t size() const noexcept {
    return __is_long() ? __l.__size_ : (__s.__size_ >> 1);
  }
  const C *data() const noexcept {
    return __is_long() ? __l.__data_ : __s.__data_;
  }
  operator basic_string_view<C, Traits>() const noexcept {
    return basic_string_view<C, Traits>(data(), size());
  }

  __attribute__((noinline)) int compare(size_t pos1, size_t n1, const C *s,
                                        size_t n2) const {
    size_t sz = size();
    if (pos1 > sz)
      __throw_out_of_range("basic_string::compare");
    size_t rlen = n1 < (sz - pos1) ? n1 : (sz - pos1);
    size_t m = rlen < n2 ? rlen : n2;
    int r = Traits::compare(data() + pos1, s, m);
    if (r != 0)
      return r;
    return rlen < n2 ? -1 : (rlen > n2 ? 1 : 0);
  }

  __attribute__((noinline)) int compare(size_t pos1, size_t n1,
                                        const basic_string &rhs) const {
    return compare(pos1, n1, rhs.data(), rhs.size());
  }

  __attribute__((noinline)) int
  compare(size_t pos1, size_t n1,
          const basic_string_view<C, Traits> &sv) const {
    return basic_string_view<C, Traits>(*this).substr(pos1, n1).compare(sv);
  }

  // Hardened `const C *` wrapper with direct verbose trap MUST NOT strip trap!
  __attribute__((noinline)) int compare(size_t pos1, size_t n1,
                                        const C *s) const {
    if (!s)
      __builtin_verbose_trap("nonnull", "string::compare(): received nullptr");
    return compare(pos1, n1, s, 4);
  }

  // 5-arg overload checks BOTH `pos1` and `pos2` -> MUST NOT register!
  __attribute__((noinline)) int compare(size_t pos1, size_t n1,
                                        const basic_string &rhs, size_t pos2,
                                        size_t n2) const {
    if (pos1 > size() || pos2 > rhs.size())
      __throw_out_of_range("basic_string::compare");
    return 0;
  }
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Direct 4-arg `compare` proved by branch guard `pos <= s.size()`.
// ON-LABEL: cir.func dso_local @_Z16guarded_cmp_cstrRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEmmPKcm(
// ON: .nochk
// OFF-LABEL: cir.func dso_local @_Z16guarded_cmp_cstrRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEmmPKcm(
// OFF-NOT: .nochk
int guarded_cmp_cstr(const std::string &s, size_t pos, size_t n, const char *p,
                     size_t m) {
  if (pos <= s.size())
    return s.compare(pos, n, p, m);
  return 0;
}

// 2. 3-arg `compare(pos, n, const basic_string &)` wrapper proved by branch.
// ON-LABEL: cir.func dso_local @_Z15guarded_cmp_strRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_mm(
// ON: .nochk
int guarded_cmp_str(const std::string &s, const std::string &rhs, size_t pos,
                    size_t n) {
  if (pos <= s.size())
    return s.compare(pos, n, rhs);
  return 0;
}

// 3. 3-arg `compare(pos, n, const string_view &)` (`substr` wrapper) proved by
//    branch guard.
// ON-LABEL: cir.func dso_local @_Z14guarded_cmp_svRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEERKNS_17basic_string_viewIcS2_EEmm(
// ON: .nochk
int guarded_cmp_sv(const std::string &s, const std::string_view &sv, size_t pos,
                   size_t n) {
  if (pos <= s.size())
    return s.compare(pos, n, sv);
  return 0;
}

// 4. `ContainerDataFlow` `SizeInterval` proof on literal `std::string("abcdef")`.
// ON-LABEL: cir.func dso_local @_Z13facts_cmp_strRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
// ON: .nochk
int facts_cmp_str(const std::string &rhs) {
  std::string s("abcdef");
  return s.compare(2, 4, rhs);
}

// 5. Negative: unguarded `compare` MUST NOT call `.nochk`.
// ON-LABEL: cir.func dso_local @_Z13unguarded_cmpRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_mm(
// ON-NOT: .nochk
// ON: cir.return
int unguarded_cmp(const std::string &s, const std::string &rhs, size_t pos,
                  size_t n) {
  return s.compare(pos, n, rhs);
}

// 6. Negative: hardened 3-arg `compare(pos, n, const char *)` with direct
//    non-null verbose trap MUST NOT strip check.
// ON-LABEL: cir.func dso_local @_Z16hardened_cmp_ptrRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEmmPKc(
// ON-NOT: .nochk
// ON: cir.return
int hardened_cmp_ptr(const std::string &s, size_t pos, size_t n,
                     const char *p) {
  if (pos <= s.size())
    return s.compare(pos, n, p);
  return 0;
}

// 7. Negative: 5-arg `compare(pos1, n1, rhs, pos2, n2)` MUST NOT call `.nochk`.
// ON-LABEL: cir.func dso_local @_Z12five_arg_cmpRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_mmmm(
// ON-NOT: .nochk
// ON: cir.return
int five_arg_cmp(const std::string &s, const std::string &rhs, size_t pos1,
                 size_t n1, size_t pos2, size_t n2) {
  if (pos1 <= s.size())
    return s.compare(pos1, n1, rhs, pos2, n2);
  return 0;
}
