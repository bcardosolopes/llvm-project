// RUN: %clang_cc1 -std=c++20 -triple armv7-linux-androideabi26 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir

// On a 32-bit target PTRDIFF_MAX is 2^31 - 1: a constant length of
// 0xFFFFFFFF keeps basic_string_view's length check, and 0x7FFFFFFF does not
// need it.

#define _LIBCPP_ASSERT_VALID_INPUT_RANGE(expression, message)                  \
  (__builtin_expect(static_cast<bool>(expression), 1)                          \
       ? (void)0                                                               \
       : __builtin_verbose_trap("libc++", "assertion " #expression             \
                                          " failed: " message "\n"))

using size_t = decltype(sizeof(0));

namespace std {
inline namespace __1 {
template <class _CharT> struct basic_string_view {
  const _CharT *__data_;
  size_t __size_;
  basic_string_view(const _CharT *__s, size_t __len)
      : __data_(__s), __size_(__len) {
    _LIBCPP_ASSERT_VALID_INPUT_RANGE(
        __len <= 0x7fffffffU,
        "string_view::string_view(_CharT *, size_t): length does not fit in "
        "difference_type");
  }
};
using string_view = basic_string_view<char>;
} // namespace __1
} // namespace std

std::string_view tooLong(const char *p) { return std::string_view(p, 0xFFFFFFFFu); }
// CHECK-LABEL: cir.func {{.*}}@_Z7tooLongPKc(
// CHECK:         cir.call @_ZNSt3__117basic_string_viewIcEC1EPKcj(
// CHECK:         cir.return

std::string_view largest(const char *p) { return std::string_view(p, 0x7FFFFFFFu); }
// CHECK-LABEL: cir.func {{.*}}@_Z7largestPKc(
// CHECK:         cir.call @_ZNSt3__117basic_string_viewIcEC1EPKcj.nochk(
// CHECK:         cir.return
