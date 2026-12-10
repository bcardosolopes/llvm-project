// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `LibcxxRedundantChecks` eliminates proven bounds assertions on C++20
// `std::span<T, dynamic_extent>` static-count / static-offset subview templates
// (`first<Count>()`, `last<Count>()`, `subspan<Offset>()` with
// `Count == dynamic_extent`, and `subspan<Offset, Count>()` with static
// `Count != dynamic_extent` when `Offset + Count` does not overflow) when a
// branch guard proves `s.size() >= Count` / `Offset` / `Offset + Count`, while
// keeping under-guarded (`s.size() >= 3` -> `first<4>()`, `s.size() >= 5` ->
// `subspan<2, 4>()`), unguarded, and overflowing (`Offset + Count` wraps) calls
// conservative.

using size_t = __SIZE_TYPE__;

namespace std {
[[noreturn]] void __glibcxx_assert_fail(const char *, int, const char *,
                                        const char *) noexcept;
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);
} // namespace std

#define __glibcxx_assert_impl(cond)                                            \
  do {                                                                         \
    if (__builtin_expect(!(cond), false))                                      \
      std::__glibcxx_assert_fail(__FILE__, __LINE__, __PRETTY_FUNCTION__,      \
                                 #cond);                                       \
  } while (false)

#define __glibcxx_assert(cond) __glibcxx_assert_impl(cond)

namespace std {
template <class T, size_t _Extent = dynamic_extent> class span {
  T *_M_ptr;
  size_t _M_extent;

public:
  constexpr span(T *p, size_t n) noexcept : _M_ptr(p), _M_extent(n) {}
  constexpr T *data() const noexcept { return _M_ptr; }
  constexpr size_t size() const noexcept { return _M_extent; }
  constexpr bool empty() const noexcept { return _M_extent == 0; }

  template <size_t _Count>
  constexpr span<T, _Count> first() const noexcept {
    if constexpr (_Extent == dynamic_extent)
      __glibcxx_assert(_Count <= size());
    return span<T, _Count>{_M_ptr, _Count};
  }

  template <size_t _Count>
  constexpr span<T, _Count> last() const noexcept {
    if constexpr (_Extent == dynamic_extent)
      __glibcxx_assert(_Count <= size());
    return span<T, _Count>{_M_ptr + (size() - _Count), _Count};
  }

  template <size_t _Offset, size_t _Count = dynamic_extent>
  constexpr span<T, _Count> subspan() const noexcept {
    if constexpr (_Extent == dynamic_extent)
      __glibcxx_assert(_Offset <= size());
    if constexpr (_Count == dynamic_extent)
      return span<T, dynamic_extent>{_M_ptr + _Offset, size() - _Offset};
    else {
      if constexpr (_Extent == dynamic_extent)
        __glibcxx_assert(_Count <= size() - _Offset);
      return span<T, _Count>{_M_ptr + _Offset, _Count};
    }
  }
};
} // namespace std

// 1. Positives: `s.size() >= 4` proves `first<4>()`, `last<4>()`, and
//    `subspan<4>()`.
// ON-LABEL: cir.func dso_local @_Z10pos_first4St4spanIiLm18446744073709551615EE
// ON: 5firstILm4EE{{.*}}.nochk
size_t pos_first4(std::span<int> s) {
  return s.size() >= 4 ? s.first<4>().size() : 0;
}

// ON-LABEL: cir.func dso_local @_Z9pos_last4St4spanIiLm18446744073709551615EE
// ON: 4lastILm4EE{{.*}}.nochk
size_t pos_last4(std::span<int> s) {
  return s.size() >= 4 ? s.last<4>().size() : 0;
}

// ON-LABEL: cir.func dso_local @_Z8pos_sub4St4spanIiLm18446744073709551615EE
// ON: 7subspanILm4ELm18446744073709551615EE{{.*}}.nochk
size_t pos_sub4(std::span<int> s) {
  return s.size() >= 4 ? s.subspan<4>().size() : 0;
}

// ON-LABEL: cir.func dso_local @_Z10pos_sub2_4St4spanIiLm18446744073709551615EE
// ON: 7subspanILm2ELm4EE{{.*}}.nochk
size_t pos_sub2_4(std::span<int> s) {
  return s.size() >= 6 ? s.subspan<2, 4>().size() : 0;
}

// ON-LABEL: cir.func dso_local @_Z10pos_sub0_8St4spanIiLm18446744073709551615EE
// ON: 7subspanILm0ELm8EE{{.*}}.nochk
size_t pos_sub0_8(std::span<int> s) {
  return s.size() >= 8 ? s.subspan<0, 8>().size() : 0;
}

// ON-LABEL: cir.func dso_local @_Z10pos_sub4_0St4spanIiLm18446744073709551615EE
// ON: 7subspanILm4ELm0EE{{.*}}.nochk
size_t pos_sub4_0(std::span<int> s) {
  return s.size() >= 4 ? s.subspan<4, 0>().size() : 0;
}

// 2. Negative: under-guarded (`s.size() >= 3` -> `first<4>()`,
//    `s.size() >= 5` -> `subspan<2, 4>()`, `s.size() >= 7` -> `subspan<0, 8>()`,
//    `s.size() >= 3` -> `subspan<4, 0>()`) and wrapping `Offset + Count` MUST
//    stay checked!
// ON-LABEL: cir.func dso_local @_Z13neg_span_tmplSt4spanIiLm18446744073709551615EE
// ON-NOT: .nochk
size_t neg_span_tmpl(std::span<int> s) {
  size_t r = 0;
  if (s.size() >= 3)
    r += s.first<4>().size();
  if (s.size() >= 5)
    r += s.subspan<2, 4>().size();
  if (s.size() >= 7)
    r += s.subspan<0, 8>().size();
  if (s.size() >= 3)
    r += s.subspan<4, 0>().size();
  if (s.size() >= 10)
    r += s.subspan<static_cast<size_t>(-2), 3>().size();
  return r;
}

// OFF-LABEL: cir.func dso_local @_Z10pos_first4St4spanIiLm18446744073709551615EE
// OFF-NOT: .nochk
