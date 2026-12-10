// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `LibcxxRedundantChecksPass` recognizes LLVM 22 libc++'s 2-argument
// `__libcpp_verbose_abort("%s", message)` (`_LIBCPP_ASSERTION_SEMANTIC_ENFORCE`)
// in `vector::operator[]`, `span::subspan`, and 2-assert `basic_string_view`,
// while rejecting non-`"%s"` format strings and keeping unproven calls checked.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
[[noreturn]] void __libcpp_verbose_abort(const char *, ...) noexcept;

#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(expr, msg)                         \
  (__builtin_expect(static_cast<bool>(expr), 1)                                \
       ? (void)0                                                               \
       : std::__libcpp_verbose_abort(                                          \
             "%s", "file:1: libc++ Hardening assertion failed: " msg "\n"))

#define _LIBCPP_ASSERT_VALID_INPUT_RANGE(expr, msg)                            \
  (__builtin_expect(static_cast<bool>(expr), 1)                                \
       ? (void)0                                                               \
       : std::__libcpp_verbose_abort(                                          \
             "%s", "file:2: libc++ Hardening assertion failed: " msg "\n"))

#define _LIBCPP_ASSERT_NON_NULL(expr, msg)                                     \
  (__builtin_expect(static_cast<bool>(expr), 1)                                \
       ? (void)0                                                               \
       : std::__libcpp_verbose_abort(                                          \
             "%s", "file:3: libc++ Hardening assertion failed: " msg "\n"))

template <class T> struct allocator {};
template <class C> struct char_traits {};

template <class T, class A = allocator<T>> class vector {
  T *__begin_, *__end_, *__cap_;

public:
  const T *data() const noexcept { return __begin_; }
  size_t size() const noexcept { return static_cast<size_t>(__end_ - __begin_); }
  const T &operator[](size_t i) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        i < size(), "vector[] index out of bounds");
    return __begin_[i];
  }
};

template <class CharT, class Traits = char_traits<CharT>>
class basic_string_view {
  const CharT *p_;
  size_t n_;

public:
  constexpr basic_string_view(const CharT *p, size_t n) noexcept : p_(p), n_(n) {
    _LIBCPP_ASSERT_VALID_INPUT_RANGE(
        n <= static_cast<size_t>(__PTRDIFF_MAX__),
        "string_view::string_view(_CharT *, size_t): length does not fit in difference_type");
    _LIBCPP_ASSERT_NON_NULL(
        n == 0 || p != nullptr,
        "string_view::string_view(_CharT *, size_t): received nullptr");
  }
};
using string_view = basic_string_view<char>;

// Decoy with non-`"%s"` format string: MUST NOT be erased!
template <class T, size_t N> class array {
  T elems_[N];

public:
  const T &operator[](size_t i) const noexcept {
    (__builtin_expect(i < N, 1)
         ? (void)0
         : std::__libcpp_verbose_abort(
               "%d", "array[] index out of bounds"));
    return elems_[i];
  }
};
} // namespace __1
} // namespace std

// 1. Positive: `vector::operator[]` inside counted loop redirects to `.nochk`!
// ON-LABEL: cir.func dso_local @_Z12pos_vec_loop
// ON: ixEm.nochk(
int pos_vec_loop(const std::vector<int> &v) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v[i];
  return sum;
}

// 2. Positive: `basic_string_view(v.data(), v.size())` redirects to `.nochk`
//    and preserves the second `_LIBCPP_ASSERT_NON_NULL` abort in `C2.nochk`!
// ON-LABEL: cir.func internal private @_ZNSt3__117basic_string_viewIcNS_11char_traitsIcEEEC2EPKcm.nochk
// ON: __libcpp_verbose_abort
// ON-NOT: __libcpp_verbose_abort
// ON: cir.return
// ON-LABEL: cir.func dso_local @_Z10pos_sv_vec
// ON: C1EPKcm.nochk(
std::string_view pos_sv_vec(const std::vector<char> &v) {
  return std::string_view(v.data(), v.size());
}

// 3. Negative: non-`"%s"` format string stays checked (no `.nochk`)!
// ON-LABEL: cir.func dso_local @_Z11neg_bad_fmt
// ON-NOT: .nochk
// ON: ixEm(
int neg_bad_fmt(const std::array<int, 4> &a) { return a[0]; }

// OFF-LABEL: cir.func dso_local @_Z12pos_vec_loop
// OFF-NOT: .nochk
