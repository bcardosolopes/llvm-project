// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++23 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `LibcxxRedundantChecks` drops proven bounds and engagement checks
// on `cuda::std::span` (`first`, `last`, `subspan`), `cuda::std::string_view`
// (`at`, `substr`, `copy`), and `cuda::std::expected` (`value`, `operator*`,
// `error`), while keeping unguarded accesses checked.

using size_t = __SIZE_TYPE__;

#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(cond, msg)                         \
  ((cond) ? (void)0 : __builtin_verbose_trap("libc++", msg))

namespace cuda {
namespace std {
inline namespace __4 {

[[noreturn]] void __throw_out_of_range(const char *);
[[noreturn]] void __throw_bad_expected_access();

template <class T> struct char_traits {};

template <class T, size_t Extent = ~size_t(0)> struct span {
  T *__data_;
  size_t __size_;
  size_t size() const noexcept { return __size_; }
  span<T> first(size_t count) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        count <= size(), "span<T>::first(count): count out of range");
    return {__data_, count};
  }
  span<T> last(size_t count) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        count <= size(), "span<T>::last(count): count out of range");
    return {__data_ + (__size_ - count), count};
  }
  span<T> subspan(size_t offset, size_t count = ~size_t(0)) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        offset <= size(), "span<T>::subspan(offset, count): offset out of range");
    size_t rem = __size_ - offset;
    return {__data_ + offset, count < rem ? count : rem};
  }
};

template <class CharT, class Traits = char_traits<CharT>>
struct basic_string_view {
  const CharT *__data_;
  size_t __size_;
  size_t size() const noexcept { return __size_; }
  const CharT &at(size_t pos) const {
    if (pos >= __size_)
      __throw_out_of_range("string_view::at");
    return __data_[pos];
  }
  basic_string_view substr(size_t pos = 0, size_t n = ~size_t(0)) const {
    if (pos > __size_)
      __throw_out_of_range("string_view::substr");
    size_t rem = __size_ - pos;
    return {__data_ + pos, n < rem ? n : rem};
  }
  size_t copy(CharT *dst, size_t n, size_t pos = 0) const {
    if (pos > __size_)
      __throw_out_of_range("string_view::copy");
    size_t rlen = n < (__size_ - pos) ? n : (__size_ - pos);
    __builtin_memcpy(dst, __data_ + pos, rlen);
    return rlen;
  }
};
using string_view = basic_string_view<char>;

template <class T, class E> struct expected {
  bool __has_val_;
  union {
    T __val_;
    E __err_;
  };
  bool has_value() const noexcept { return __has_val_; }
  const T &operator*() const & noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        has_value(), "expected::operator* requires the expected to contain a value");
    return __val_;
  }
  const T &value() const & {
    if (!__has_val_)
      __throw_bad_expected_access();
    return __val_;
  }
  const E &error() const & noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !has_value(), "expected::error requires the expected to contain an error");
    return __err_;
  }
};

} // namespace __4
} // namespace std
} // namespace cuda

// 1. Positive: `cuda::std::span` `first`, `last`, `subspan` after `k <= s.size()`.
// ON-LABEL: cir.func dso_local @_Z16pos_cuda_span_slN4cuda3std3__44spanIiLm18446744073709551615EEEmi
// ON: 5firstEm.nochk
// ON: 4lastEm.nochk
// ON: 7subspanEmm.nochk
size_t pos_cuda_span_sl(cuda::std::span<int> s, size_t k, int mode) {
  if (k <= s.size()) {
    if (mode == 0)
      return s.first(k).size();
    if (mode == 1)
      return s.last(k).size();
    return s.subspan(k, 2).size();
  }
  return 0;
}

// 2. Negative: unguarded `cuda::std::span::subspan` MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z16neg_cuda_span_slN4cuda3std3__44spanIiLm18446744073709551615EEEm
// ON-NOT: .nochk
size_t neg_cuda_span_sl(cuda::std::span<int> s, size_t k) {
  return s.subspan(k, 2).size();
}

// 3. Positive: `cuda::std::string_view` `at`, `substr`, `copy` with proven bounds.
// ON-LABEL: cir.func dso_local @_Z14pos_cuda_sv_okN4cuda3std3__417basic_string_viewIcNS1_11char_traitsIcEEEEmPc
// ON: 2atEm.nochk
// ON: 6substrEmm.nochk
// ON: 4copyEPcmm.nochk
size_t pos_cuda_sv_ok(cuda::std::string_view sv, size_t k, char *dst) {
  size_t r = 0;
  if (k < sv.size())
    r += (size_t)(unsigned char)sv.at(k);
  if (k <= sv.size())
    r += sv.substr(k, 4).size();
  if (k <= sv.size())
    r += sv.copy(dst, 4, k);
  return r;
}

// 4. Negative: unguarded `cuda::std::string_view::substr` MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z15neg_cuda_sv_oobN4cuda3std3__417basic_string_viewIcNS1_11char_traitsIcEEEEm
// ON-NOT: .nochk
size_t neg_cuda_sv_oob(cuda::std::string_view sv, size_t k) {
  return sv.substr(k, 4).size();
}

// 5. Positive: `cuda::std::expected` `value()`, `operator*` after `has_value()`
//    and `error()` in `else` branch!
// ON-LABEL: cir.func dso_local @_Z15pos_cuda_exp_okRKN4cuda3std3__48expectedIiiEE
// ON: 5valueEv.nochk
// ON: deEv.nochk
// ON: 5errorEv.nochk
int pos_cuda_exp_ok(const cuda::std::expected<int, int> &e) {
  if (e.has_value())
    return e.value() + *e;
  else
    return e.error();
}

// 6. Negative: unguarded `cuda::std::expected::value()` MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z16neg_cuda_exp_ungRKN4cuda3std3__48expectedIiiEE
// ON-NOT: .nochk
int neg_cuda_exp_ung(const cuda::std::expected<int, int> &e) {
  return e.value();
}

// OFF-NOT: .nochk
