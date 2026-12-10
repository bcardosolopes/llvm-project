// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `stdSpanStaticSliceMinSize` admits libc++'s partial specialization
// `template <typename T> class span<T, dynamic_extent>` (while rejecting
// explicit specializations `span<UserTag, dynamic_extent>`), proving
// `first<Count>()`, `last<Count>()`, and `subspan<Offset>()` (with
// `Count == dynamic_extent`) on libc++'s hardening assertions.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
[[noreturn]] void __libcpp_verbose_abort(const char *, ...) noexcept;
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);
} // namespace __1
} // namespace std

#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(cond, msg)                         \
  ((cond) ? (void)0 : std::__1::__libcpp_verbose_abort("%s", msg))

namespace std {
inline namespace __1 {

template <class T, size_t Extent = dynamic_extent> class span {
  T *__data_;

public:
  constexpr span(T *p, size_t) noexcept : __data_(p) {}
  constexpr size_t size() const noexcept { return Extent; }
};

// Matches real `libcxx/include/span:423`: dynamic-extent partial spec.
template <class T> class span<T, dynamic_extent> {
  T *__data_;
  size_t __size_;

public:
  constexpr span(T *p, size_t n) noexcept : __data_(p), __size_(n) {}
  constexpr size_t size() const noexcept { return __size_; }

  template <size_t _Count>
  constexpr span<T, _Count> first() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        _Count <= size(), "span<T>::first<Count>(): Count out of range");
    return span<T, _Count>{__data_, _Count};
  }

  template <size_t _Count>
  constexpr span<T, _Count> last() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        _Count <= size(), "span<T>::last<Count>(): Count out of range");
    return span<T, _Count>{__data_ + size() - _Count, _Count};
  }

  template <size_t _Offset, size_t _Count = dynamic_extent>
  constexpr span<T, _Count> subspan() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        _Offset <= size(),
        "span<T>::subspan<Offset, Count>(): Offset out of range");
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        _Count == dynamic_extent || _Count <= size() - _Offset,
        "span<T>::subspan<Offset, Count>(): Offset + Count out of range");
    return span<T, _Count>{__data_ + _Offset,
                           _Count == dynamic_extent ? size() - _Offset : _Count};
  }
};

struct UserTag {};
template <> class span<UserTag, dynamic_extent> {
  UserTag *__data_;
  size_t __size_;

public:
  constexpr size_t size() const noexcept { return __size_; }
  template <size_t _Count> constexpr size_t first() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        _Count <= size(), "span<T>::first<Count>(): Count out of range");
    return _Count;
  }
};

} // namespace __1
} // namespace std

// ON-LABEL: cir.func dso_local @_Z13pos_lc_first4NSt3__14spanIiLm18446744073709551615EEE
// ON: 5firstILm4EE{{.*}}.nochk
size_t pos_lc_first4(std::span<int> s) {
  return s.size() >= 4 ? s.first<4>().size() : 0;
}

// ON-LABEL: cir.func dso_local @_Z12pos_lc_last4NSt3__14spanIiLm18446744073709551615EEE
// ON: 4lastILm4EE{{.*}}.nochk
size_t pos_lc_last4(std::span<int> s) {
  return s.size() >= 4 ? s.last<4>().size() : 0;
}

// ON-LABEL: cir.func dso_local @_Z11pos_lc_sub4NSt3__14spanIiLm18446744073709551615EEE
// ON: 7subspanILm4ELm18446744073709551615EE{{.*}}.nochk
size_t pos_lc_sub4(std::span<int> s) {
  return s.size() >= 4 ? s.subspan<4>().size() : 0;
}

// Negative: explicit specialization `span<UserTag, dynamic_extent>` and
// under-guarded `s.size() >= 3 -> first<4>()` stay checked!
// ON-LABEL: cir.func dso_local @_Z10neg_lc_expNSt3__14spanINS_7UserTagELm18446744073709551615EEENS0_IiLm18446744073709551615EEE
// ON-NOT: .nochk
size_t neg_lc_exp(std::span<std::UserTag> u, std::span<int> s) {
  size_t r = 0;
  if (u.size() >= 4)
    r += u.first<4>();
  if (s.size() >= 3)
    r += s.first<4>().size();
  return r;
}

// OFF-LABEL: cir.func dso_local @_Z13pos_lc_first4NSt3__14spanIiLm18446744073709551615EEE
// OFF-NOT: .nochk
