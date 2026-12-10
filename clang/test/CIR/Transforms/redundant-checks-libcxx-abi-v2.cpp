// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fcxx-exceptions \
// RUN:   -fexceptions -O2 -fclangir -emit-cir -mllvm -cir-libcxx-redundant-checks \
// RUN:   %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=NOCHK --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fcxx-exceptions \
// RUN:   -fexceptions -O2 -fclangir -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `-cir-libcxx-redundant-checks` recognizes libc++ ABI v2
// (`std::__2::__libcpp_verbose_abort`) via
// `cir::consumeMangledStdLibcxxNamespace`:
// - Positive: loop `vector::operator[]`, `while (!v.empty()) v.pop_back()`,
//   `span::first`, and selective trap-0 `span::subspan` specialize to `.nochk`.
// - Negative: unguarded calls stay checked, and non-libc++ inline namespaces
//   (`std::__cxx11::__libcpp_verbose_abort`) are NOT treated as check ops.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __2 {
[[noreturn]] void __libcpp_verbose_abort(const char *fmt, ...);

#define _LIBCPP_VERBOSE_ABORT(...) std::__2::__libcpp_verbose_abort(__VA_ARGS__)
#define _LIBCPP_ASSERT(expression, message)                                    \
  (__builtin_expect(static_cast<bool>(expression), 1)                          \
       ? (void)0                                                               \
       : _LIBCPP_VERBOSE_ABORT("%s:%d: assertion %s failed: %s\n",             \
                               __builtin_FILE(), __builtin_LINE(),             \
                               #expression, message))
#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(expression, message)               \
  _LIBCPP_ASSERT(expression, message)

template <class T> struct allocator {};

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
  span<T, dynamic_extent> subspan(size_t offset,
                                  size_t count = dynamic_extent) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        offset <= size(), "span<T>::subspan(offset, count): offset out of range");
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        count == dynamic_extent || count <= size() - offset,
        "span<T>::subspan(offset, count): offset + count out of range");
    return {p_ + offset, count == dynamic_extent ? size() - offset : count};
  }
};

} // namespace __2

inline namespace __cxx11 {
[[noreturn]] void __libcpp_verbose_abort(const char *fmt, ...);
template <class T> struct allocator {};
template <class T, class Alloc = allocator<T>> class vector {
  T *b_, *e_, *c_;
public:
  size_t size() const noexcept { return static_cast<size_t>(e_ - b_); }
  T &operator[](size_t i) noexcept {
    (__builtin_expect(static_cast<bool>(i < size()), 1)
         ? (void)0
         : std::__cxx11::__libcpp_verbose_abort("%s", "oob"));
    return b_[i];
  }
};
} // namespace __cxx11
} // namespace std

// CIR-LABEL: cir.func dso_local @_Z12pos_v2_loopsRNSt3__26vectorIiNS_9allocatorIiEEEENS_4spanIiLm18446744073709551615EEEm
// CIR: cir.call @_ZNSt3__26vectorIiNS_9allocatorIiEEEixEm.nochk
// CIR: cir.call @_ZNSt3__26vectorIiNS_9allocatorIiEEE8pop_backEv.nochk
// CIR: cir.call @_ZNKSt3__24spanIiLm18446744073709551615EE5firstEm.nochk
// OFF-NOT: .nochk
int pos_v2_loops(std::__2::vector<int> &v, std::__2::span<int> sp, size_t off) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v[i];
  while (!v.empty())
    v.pop_back();
  if (off <= sp.size()) {
    auto a = sp.first(off);
    sum += static_cast<int>(a.size());
  }
  return sum;
}

// CIR-LABEL: cir.func dso_local @_Z14pos_v2_subspanNSt3__24spanIiLm18446744073709551615EEEmm
// CIR: cir.call @_ZNKSt3__24spanIiLm18446744073709551615EE7subspanEmm.nochk
int pos_v2_subspan(std::__2::span<int> sp, size_t off, size_t cnt) {
  if (off <= sp.size())
    return static_cast<int>(sp.subspan(off, cnt).size());
  return 0;
}

// CIR-LABEL: cir.func dso_local @_Z14neg_v2_unguardRNSt3__26vectorIiNS_9allocatorIiEEEEm
// CIR-NOT: .nochk
// CIR: cir.call @_ZNSt3__26vectorIiNS_9allocatorIiEEEixEm(
int neg_v2_unguard(std::__2::vector<int> &v, size_t i) { return v[i]; }

// CIR-LABEL: cir.func dso_local @_Z17neg_cxx11_verboseRNSt7__cxx116vectorIiNS_9allocatorIiEEEE
// CIR-NOT: .nochk
// CIR: cir.call @_ZNSt7__cxx116vectorIiNS_9allocatorIiEEEixEm(
int neg_cxx11_verbose(std::__cxx11::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i)
    s += v[i];
  return s;
}

// `.nochk` clones for `operator[]`, `pop_back`, and `first` have ZERO
// `__libcpp_verbose_abort`; `subspan.nochk` keeps EXACTLY ONE (for `count`).
// NOCHK-DAG: cir.func internal private @_ZNSt3__26vectorIiNS_9allocatorIiEEEixEm.nochk
// NOCHK-DAG: cir.func internal private @_ZNSt3__26vectorIiNS_9allocatorIiEEE8pop_backEv.nochk
// NOCHK-DAG: cir.func internal private @_ZNKSt3__24spanIiLm18446744073709551615EE5firstEm.nochk
// NOCHK-DAG: cir.func internal private @_ZNKSt3__24spanIiLm18446744073709551615EE7subspanEmm.nochk
