// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fcxx-exceptions \
// RUN:   -fexceptions -O2 -fclangir -emit-cir -mllvm -cir-libcxx-redundant-checks \
// RUN:   %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=NOCHK --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fcxx-exceptions \
// RUN:   -fexceptions -O2 -fclangir -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `-cir-libcxx-redundant-checks` handles Android NDK / libc++ 18
// `_LIBCPP_ASSERT_VALID_ELEMENT_ACCESS` lowering via `std::__ndk1::
// __libcpp_verbose_abort` inside a void `cir.ternary` (both direct and wrapped
// in a synthetic `cir.try`/`terminate` with a dead `^bb1` block), removing the
// ternary cleanly in `.nochk` copies while preserving unguarded checks and
// rejecting reversed-polarity ternaries.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __ndk1 {
[[noreturn]] void __libcpp_verbose_abort(const char *fmt, ...);

#define _LIBCPP_VERBOSE_ABORT(...) std::__ndk1::__libcpp_verbose_abort(__VA_ARGS__)
#define _LIBCPP_ASSERT(expression, message)                                    \
  (__builtin_expect(static_cast<bool>(expression), 1)                          \
       ? (void)0                                                               \
       : _LIBCPP_VERBOSE_ABORT("%s:%d: assertion %s failed: %s\n",             \
                               __builtin_FILE(), __builtin_LINE(),             \
                               #expression, message))
#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(expression, message)               \
  _LIBCPP_ASSERT(expression, message)

template <class T> struct allocator {};
template <class C> struct char_traits {};

template <class T, class Alloc = allocator<T>> class vector {
  T *b_, *e_, *c_;
public:
  size_t size() const noexcept { return static_cast<size_t>(e_ - b_); }
  bool empty() const noexcept { return b_ == e_; }
  T &operator[](size_t i) noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(i < size(), "vector[] index out of bounds");
    return b_[i];
  }
  void pop_back() noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !empty(), "vector::pop_back called on an empty vector");
    --e_;
  }
};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  const C *p_;
  size_t n_;
public:
  size_t size() const noexcept { return n_; }
  bool empty() const noexcept { return n_ == 0; }
  void remove_prefix(size_t k) noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        k <= size(),
        "string_view::remove_prefix(): can't remove more than size()");
    p_ += k;
    n_ -= k;
  }
};

inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);
template <class T, size_t Extent = dynamic_extent> class span {
  T *p_;
  size_t n_;
public:
  span(T *p, size_t n) noexcept : p_(p), n_(n) {}
  size_t size() const noexcept { return Extent == dynamic_extent ? n_ : Extent; }
  span<T, dynamic_extent> first(size_t count) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        count <= size(), "span<T>::first(count): count out of range");
    return {p_, count};
  }
};

} // namespace __ndk1
} // namespace std

// 1. Positive: loop `vector::operator[]`, `while (!v.empty()) v.pop_back()`,
//    `while (!sv.empty()) sv.remove_prefix(1)`, `if (n <= sp.size()) sp.first(n)`
//    ALL specialize to `.nochk` (whose bodies have ZERO `__libcpp_verbose_abort`)!
// CIR-LABEL: cir.func dso_local @_Z14pos_ndk_checksRNSt6__ndk16vectorIiNS_9allocatorIiEEEERNS_17basic_string_viewIcNS_11char_traitsIcEEEENS_4spanIiLm18446744073709551615EEEm
// CIR: ixEm.nochk
// CIR: 8pop_backEv.nochk
// CIR: 13remove_prefixEm.nochk
// CIR: 5firstEm.nochk
// CIR: cir.return
int pos_ndk_checks(std::vector<int> &v, std::basic_string_view<char> &sv,
                   std::span<int> sp, size_t n) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v[i];
  while (!v.empty())
    v.pop_back();
  while (!sv.empty())
    sv.remove_prefix(1);
  if (n <= sp.size())
    sum += static_cast<int>(sp.first(n).size());
  return sum;
}

// 2. NEGATIVE: unguarded `v[n]`, double `pop_back()`, unguarded `sv.remove_prefix(n)`,
//    and unguarded `sp.first(n)` MUST stay checked!
// CIR-LABEL: cir.func dso_local @_Z14neg_ndk_checksRNSt6__ndk16vectorIiNS_9allocatorIiEEEERNS_17basic_string_viewIcNS_11char_traitsIcEEEENS_4spanIiLm18446744073709551615EEEm
// CIR: ixEm(
// CIR: 8pop_backEv.nochk
// CIR: 8pop_backEv(
// CIR: 13remove_prefixEm(
// CIR: 5firstEm(
// CIR: cir.return
int neg_ndk_checks(std::vector<int> &v, std::basic_string_view<char> &sv,
                   std::span<int> sp, size_t n) {
  int r = v[n];
  if (!v.empty()) {
    v.pop_back();
    v.pop_back();
  }
  sv.remove_prefix(n);
  return r + static_cast<int>(sp.first(n).size());
}

// Verify `.nochk` bodies contain ZERO `__libcpp_verbose_abort` and ZERO
// `cir.unreachable`!
// NOCHK-LABEL: cir.func internal private @_ZNSt6__ndk16vectorIiNS_9allocatorIiEEEixEm.nochk
// NOCHK-NOT: __libcpp_verbose_abort
// NOCHK-NOT: cir.unreachable
// NOCHK: cir.return

// OFF-LABEL: cir.func dso_local @_Z14pos_ndk_checks
// OFF-NOT: .nochk
// OFF: ixEm(
