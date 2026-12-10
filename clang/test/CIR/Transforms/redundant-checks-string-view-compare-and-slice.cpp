// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `LibcxxRedundantChecks`:
// 1. Drops proven `substr` throw checks inside 3-arg and 4-arg
//    `std::basic_string_view::compare(pos1, n1, sv | cstr[, n2])` wrappers
//    (both `pos1 == 0` on untracked params and branch-guarded `pos1 <= size()`),
//    while keeping unguarded calls and 5-arg `(pos1, n1, sv, pos2, n2)` checked.
// 2. Uses `provenBySizeFacts` for `Accessor::SlicePos` on tracked
//    `std::basic_string` (`s.substr(k, n)` / `s.erase(k, n)` when
//    `facts.size.lo >= k`), while keeping out-of-bounds `k > size.lo` checked.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
[[noreturn]] void __throw_out_of_range(const char *);
template <class C> struct char_traits {
  static size_t length(const C *s) noexcept;
  static int compare(const C *a, const C *b, size_t n) noexcept;
};
template <class T> struct allocator {};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  const C *__data_;
  size_t __size_;

public:
  constexpr basic_string_view() noexcept : __data_(nullptr), __size_(0) {}
  constexpr basic_string_view(const C *s) noexcept
      : __data_(s), __size_(Traits::length(s)) {}
  constexpr basic_string_view(const C *s, size_t n) noexcept
      : __data_(s), __size_(n) {}
  constexpr size_t size() const noexcept { return __size_; }
  constexpr basic_string_view substr(size_t pos = 0,
                                     size_t n = ~size_t(0)) const {
    if (pos > __size_)
      __throw_out_of_range("string_view::substr");
    size_t rlen = n < (__size_ - pos) ? n : (__size_ - pos);
    return basic_string_view(__data_ + pos, rlen);
  }
  constexpr int compare(basic_string_view sv) const noexcept {
    size_t rlen = __size_ < sv.__size_ ? __size_ : sv.__size_;
    int r = Traits::compare(__data_, sv.__data_, rlen);
    if (r != 0)
      return r;
    return __size_ < sv.__size_ ? -1 : (__size_ > sv.__size_ ? 1 : 0);
  }
  constexpr int compare(size_t pos1, size_t n1, basic_string_view sv) const {
    return substr(pos1, n1).compare(sv);
  }
  constexpr int compare(size_t pos1, size_t n1, const C *s) const {
    return substr(pos1, n1).compare(basic_string_view(s));
  }
  constexpr int compare(size_t pos1, size_t n1, const C *s, size_t n2) const {
    return substr(pos1, n1).compare(basic_string_view(s, n2));
  }
  constexpr int compare(size_t pos1, size_t n1, basic_string_view sv,
                        size_t pos2, size_t n2) const {
    return substr(pos1, n1).compare(sv.substr(pos2, n2));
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

public:
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  size_t size() const noexcept;
  basic_string &erase(size_t pos = 0, size_t n = ~size_t(0)) {
    if (pos > size())
      __throw_out_of_range("basic_string::erase");
    return *this;
  }
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Positive: `pos1 == 0` on untracked `string_view` param calls `.nochk` on
//    all three `compare(0, n, sv | cstr[, n2])` overloads!
// ON-LABEL: cir.func dso_local @_Z13sv_cmp_zero_pNSt3__117basic_string_viewIcNS_11char_traitsIcEEEES3_PKcm(
// ON: cir.call @_ZNKSt3__117basic_string_viewIcNS_11char_traitsIcEEE7compareEmmS3_.nochk(
// ON: cir.call @_ZNKSt3__117basic_string_viewIcNS_11char_traitsIcEEE7compareEmmPKc.nochk(
// ON: cir.call @_ZNKSt3__117basic_string_viewIcNS_11char_traitsIcEEE7compareEmmPKcm.nochk(
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z13sv_cmp_zero_pNSt3__117basic_string_viewIcNS_11char_traitsIcEEEES3_PKcm(
// OFF: cir.call @_ZNKSt3__117basic_string_viewIcNS_11char_traitsIcEEE7compareEmmS3_(
int sv_cmp_zero_p(std::string_view sv, std::string_view pfx, const char *s,
                  size_t n) {
  return sv.compare(0, 4, pfx) + sv.compare(0, 4, s) + sv.compare(0, 4, s, n);
}

// 2. Positive: branch-guarded `pos <= sv.size()` calls `.nochk`!
// ON-LABEL: cir.func dso_local @_Z14sv_cmp_guardedNSt3__117basic_string_viewIcNS_11char_traitsIcEEEEmmPKc(
// ON: cir.call @_ZNKSt3__117basic_string_viewIcNS_11char_traitsIcEEE7compareEmmPKc.nochk(
// ON: cir.return
int sv_cmp_guarded(std::string_view sv, size_t pos, size_t n, const char *s) {
  if (pos <= sv.size())
    return sv.compare(pos, n, s);
  return -1;
}

// 3. Positive: tracked `std::string` with `size.lo == 16 >= 8` calls
//    `erase.nochk` via `provenBySizeFacts`!
// ON-LABEL: cir.func dso_local @_Z17str_erase_trackedv()
// ON: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE5eraseEmm.nochk(
// ON: cir.return
size_t str_erase_tracked() {
  std::string s("https://mars.org");
  s.erase(8, 4);
  return s.size();
}

// 4. Negative: unguarded `pos`, 5-arg `compare(..., pos2, n2)`, and
//    out-of-bounds `std::string("hi").erase(8, 4)` MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z16neg_checks_stay_NSt3__117basic_string_viewIcNS_11char_traitsIcEEEES3_mm(
// ON: cir.call @_ZNKSt3__117basic_string_viewIcNS_11char_traitsIcEEE7compareEmmPKc(
// ON: cir.call @_ZNKSt3__117basic_string_viewIcNS_11char_traitsIcEEE7compareEmmS3_mm(
// ON: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE5eraseEmm(
// ON: cir.return
int neg_checks_stay_(std::string_view sv, std::string_view o, size_t p1,
                     size_t p2) {
  int a = sv.compare(p1, 4, "http");
  int b = sv.compare(0, 4, o, p2, 2);
  std::string s("hi");
  s.erase(8, 4);
  return a + b + (int)s.size();
}
