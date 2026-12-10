// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-libcxx-redundant-checks -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: FileCheck --input-file=%t.cir --check-prefix=CLONES %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s

// Verifies `-cir-libcxx-redundant-checks` erases ONLY the leading
// `offset <= size()` check of `std::span::subspan(offset, count)` when the
// caller proves `offset <= span.size()` (for both `libc++` and `libstdc++`
// hardening shapes), while leaving the `count` range check intact in the
// `.nochk` clone whenever `count != dynamic_extent`, and keeping the original
// checked `subspan` when `offset` is unproven.

using size_t = __SIZE_TYPE__;

#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(cond, msg)                         \
  ((cond) ? (void)0 : __builtin_verbose_trap("libc++", msg))

#define __glibcxx_assert(cond)                                                 \
  do {                                                                         \
    if (!(cond))                                                               \
      std::__glibcxx_assert_fail(__FILE__, __LINE__, __PRETTY_FUNCTION__,      \
                                 #cond);                                       \
  } while (false)

namespace std {
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);
[[noreturn]] void __libcpp_verbose_abort(const char *, ...) noexcept;
[[noreturn]] void __glibcxx_assert_fail(const char *, int, const char *,
                                        const char *) noexcept;

// Exercise both `libc++` and `libstdc++` hardening shapes via two element types.
template <class T, size_t Extent = dynamic_extent> class span {
  T *ptr_;
  size_t len_;

public:
  constexpr span(T *p, size_t n) noexcept : ptr_(p), len_(n) {}
  constexpr size_t size() const noexcept { return len_; }
  constexpr T *data() const noexcept { return ptr_; }

  // libc++ shape (2 assertions: offset check, then count check).
  span<T, dynamic_extent> subspan(size_t __offset,
                                  size_t __count = dynamic_extent) const
      noexcept
    requires(sizeof(T) == 4)
  {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        __offset <= size(),
        "span<T, N>::subspan(offset, count): offset out of range");
    if (__count == dynamic_extent)
      return {data() + __offset, size() - __offset};
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        __count <= size() - __offset,
        "span<T, N>::subspan(offset, count): offset + count out of range");
    return {data() + __offset, __count};
  }

  // libstdc++ shape (3 assertions: offset check, then two count checks).
  span<T, dynamic_extent> subspan(size_t __offset,
                                  size_t __count = dynamic_extent) const
      noexcept
    requires(sizeof(T) == 8)
  {
    __glibcxx_assert(__offset <= size());
    if (__count == dynamic_extent)
      __count = this->size() - __offset;
    else {
      __glibcxx_assert(__count <= size());
      __glibcxx_assert(__offset + __count <= size());
    }
    return {this->data() + __offset, __count};
  }
};
} // namespace std

// OFF-NOT: .nochk

// 1. Proven `off <= s.size()` on libc++ shape -> calls `.nochk`.
// CHECK-LABEL: cir.func dso_local @_Z15pos_libcxx_1argSt4spanIiLm18446744073709551615EEm
// CHECK: cir.call @{{.*}}subspan{{.*}}.nochk
std::span<int> pos_libcxx_1arg(std::span<int> s, size_t off) {
  if (off <= s.size())
    return s.subspan(off);
  return s;
}

// 2. Proven `off <= s.size()` with explicit `count` on libc++ shape -> calls
//    `.nochk`, which keeps the 2nd (`offset + count`) check intact!
// CHECK-LABEL: cir.func dso_local @_Z15pos_libcxx_2argSt4spanIiLm18446744073709551615EEmm
// CHECK: cir.call @{{.*}}subspan{{.*}}.nochk
std::span<int> pos_libcxx_2arg(std::span<int> s, size_t off, size_t count) {
  if (off <= s.size())
    return s.subspan(off, count);
  return s;
}

// 3. Proven `off <= s.size()` on libstdc++ shape -> calls `.nochk`.
// CHECK-LABEL: cir.func dso_local @_Z16pos_glibcxx_1argSt4spanIlLm18446744073709551615EEm
// CHECK: cir.call @{{.*}}subspan{{.*}}.nochk
std::span<long> pos_glibcxx_1arg(std::span<long> s, size_t off) {
  if (off <= s.size())
    return s.subspan(off);
  return s;
}

// 4. Negative: unproven `off` -> must keep checked `subspan` (no `.nochk`).
// CHECK-LABEL: cir.func dso_local @_Z12neg_unprovenSt4spanIiLm18446744073709551615EEm
// CHECK-NOT: .nochk
// CHECK: cir.call @{{.*}}subspan
std::span<int> neg_unproven(std::span<int> s, size_t off) {
  return s.subspan(off);
}

// Verify `.nochk` clones erased ONLY trap 0 and preserved the `count` trap(s)!
// CLONES-LABEL: cir.func internal private {{.*}}subspan{{.*}}QeqstT_Li4E.nochk
// CLONES: cir.call_llvm_intrinsic "trap"
// CLONES-NOT: cir.call_llvm_intrinsic "trap"
// CLONES: cir.return

// CLONES-LABEL: cir.func internal private {{.*}}subspan{{.*}}QeqstT_Li8E.nochk
// CLONES: cir.call @_ZSt21__glibcxx_assert_fail
// CLONES: cir.call @_ZSt21__glibcxx_assert_fail
// CLONES-NOT: cir.call @_ZSt21__glibcxx_assert_fail
// CLONES: cir.return
