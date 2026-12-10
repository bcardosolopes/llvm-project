// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `-cir-libcxx-redundant-checks` eliminates redundant `pos <= s.size()`
// out_of_range checks on libc++-style `std::basic_string` substring
// constructors (`basic_string(src, pos[, n][, alloc])`) and `basic_string::substr`
// wrappers delegating to them, while keeping unguarded and wrong-object calls
// checked.

using size_t = __SIZE_TYPE__;

namespace std {
[[noreturn]] void __throw_out_of_range(const char *);

template <class C> struct char_traits {};
template <class T> struct allocator {
  allocator() noexcept {}
};

inline namespace __1 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  C *__data_;
  size_t __size_;
  size_t __cap_;

  [[noreturn]] void __throw_out_of_range() const {
    std::__throw_out_of_range("basic_string");
  }
  void __init(const C *s, size_t n);

public:
  static constexpr size_t npos = ~size_t(0);
  basic_string() noexcept : __data_(nullptr), __size_(0), __cap_(0) {}
  size_t size() const noexcept { return __size_; }
  const C *data() const noexcept { return __data_; }

  basic_string(const basic_string &str, size_t pos, size_t n,
               const Alloc &a = Alloc()) {
    size_t sz = str.size();
    if (pos > sz)
      __throw_out_of_range();
    size_t rlen = sz - pos;
    if (n < rlen)
      rlen = n;
    __init(str.data() + pos, rlen);
  }

  basic_string(const basic_string &str, size_t pos, const Alloc &a = Alloc()) {
    size_t sz = str.size();
    if (pos > sz)
      __throw_out_of_range();
    __init(str.data() + pos, sz - pos);
  }

  basic_string substr(size_t pos = 0, size_t n = npos) const & {
    return basic_string(*this, pos, n);
  }
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

// 1. Positive: guarded `substr`, zero-pos `substr(0, n)`, and guarded 3-arg /
//    2-arg substring constructors all route to `.nochk`!
// ON-LABEL: cir.func dso_local @_Z18pos_substr_guarded
// ON: cir.call @_ZNKRSt3__112basic_stringIcSt11char_traitsIcESaIcEE6substrEmm.nochk
// ON-LABEL: cir.func dso_local @_Z15pos_substr_zero
// ON: cir.call @_ZNKRSt3__112basic_stringIcSt11char_traitsIcESaIcEE6substrEmm.nochk
// ON-LABEL: cir.func dso_local @_Z15pos_ctor3_guard
// ON: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEEC2ERKS4_mmRKS3_.nochk
// ON-LABEL: cir.func dso_local @_Z15pos_ctor2_guard
// ON: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEEC2ERKS4_mRKS3_.nochk
std::string pos_substr_guarded(const std::string &s, size_t pos, size_t n) {
  if (pos <= s.size())
    return s.substr(pos, n);
  return {};
}

std::string pos_substr_zero(const std::string &s, size_t n) {
  return s.substr(0, n);
}

std::string pos_ctor3_guard(const std::string &s, size_t pos, size_t n) {
  if (pos <= s.size())
    return std::string(s, pos, n);
  return {};
}

std::string pos_ctor2_guard(const std::string &s, size_t pos) {
  if (pos <= s.size())
    return std::string(s, pos);
  return {};
}

// 2. Negative: unguarded `substr` and wrong-object guard MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z20neg_substr_unguarded
// ON: cir.call @_ZNKRSt3__112basic_stringIcSt11char_traitsIcESaIcEE6substrEmm(
// ON-NOT: .nochk
// ON-LABEL: cir.func dso_local @_Z19neg_ctor3_wrong_obj
// ON: cir.call @_ZNSt3__112basic_stringIcSt11char_traitsIcESaIcEEC1ERKS4_mmRKS3_(
// ON-NOT: .nochk
std::string neg_substr_unguarded(const std::string &s, size_t pos, size_t n) {
  return s.substr(pos, n);
}

std::string neg_ctor3_wrong_obj(const std::string &a, const std::string &b,
                                size_t pos, size_t n) {
  if (pos <= a.size())
    return std::string(b, pos, n);
  return {};
}

// OFF-NOT: .nochk
