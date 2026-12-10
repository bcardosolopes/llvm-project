// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `LibcxxRedundantChecksPass::isBoundedLength` eliminates the
// `_LIBCPP_ASSERT_VALID_INPUT_RANGE` (`len <= PTRDIFF_MAX`) trap in
// `std::basic_string_view(const C *, size_t)` when `len` comes from `size()` or
// `length()` of `folly::basic_fbstring<..., fbstring_core<...>>`, or `size()`
// of `folly::fbvector`, `folly::small_vector`, `std::inplace_vector`, or
// `cuda::std::inplace_vector`, while keeping `folly::Range::size()`, custom
// containers, and runtime `size_t` lengths trapped.

using size_t = __SIZE_TYPE__;
using ptrdiff_t = __PTRDIFF_TYPE__;

#define _LIBCPP_ASSERT_VALID_INPUT_RANGE(expr, msg)                            \
  ((expr) ? (void)0 : __builtin_verbose_trap("valid-input-range", msg))
#define _LIBCPP_ASSERT_NON_NULL(expr, msg)                                     \
  ((expr) ? (void)0 : __builtin_verbose_trap("non-null", msg))

namespace std {
inline namespace __1 {
template <class T> struct allocator {};
template <class T> struct char_traits {};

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
  constexpr size_t size() const noexcept { return n_; }
};

using string_view = basic_string_view<char>;

template <class T, size_t N> class inplace_vector {
  size_t sz_;
  T data_[N];

public:
  const T *data() const noexcept;
  size_t size() const noexcept;
};
} // namespace __1
} // namespace std

namespace cuda {
namespace std {
inline namespace __4 {
template <class T, size_t N> class inplace_vector {
  size_t sz_;
  T data_[N];

public:
  const T *data() const noexcept;
  size_t size() const noexcept;
};
} // namespace __4
} // namespace std
} // namespace cuda

namespace folly {
template <class C> class fbstring_core {};
template <class E, class T = std::char_traits<E>, class A = std::allocator<E>,
          class Storage = fbstring_core<E>>
class basic_fbstring {
  Storage s_;

public:
  const E *data() const noexcept;
  size_t size() const noexcept;
  size_t length() const noexcept;
};
using fbstring = basic_fbstring<char>;

template <class T, class A = std::allocator<T>> class fbvector {
  T *b_, *e_, *c_;

public:
  const T *data() const noexcept;
  size_t size() const noexcept;
};

template <class T, size_t M = 1> class small_vector {
  size_t sz_;

public:
  const T *data() const noexcept;
  size_t size() const noexcept;
};

template <class Iter> class Range {
  Iter b_, e_;

public:
  Iter data() const noexcept;
  size_t size() const noexcept;
};
} // namespace folly

struct UserBuf {
  const char *data() const noexcept;
  size_t size() const noexcept;
};


// Verify the `.nochk` base-object ctor keeps the second
// `_LIBCPP_ASSERT_NON_NULL` trap while erasing the first `StringViewLength`
// trap!
// ON-LABEL: cir.func internal private @_ZNSt3__117basic_string_viewIcNS_11char_traitsIcEEEC2EPKcm.nochk
// ON: cir.call_llvm_intrinsic "trap"
// ON-NOT: cir.call_llvm_intrinsic "trap"
// ON: cir.return

// 1. Positive: all 5 owning contiguous containers redirect to `.nochk`!
// ON-LABEL: cir.func dso_local @_Z13pos_fbstr_sz_RKN5folly14basic_fbstringIcNSt3__111char_traitsIcEENS1_9allocatorIcEENS_13fbstring_coreIcEEEE
// ON: cir.call @{{.*}}basic_string_view{{.*}}.nochk(
std::string_view pos_fbstr_sz_(const folly::fbstring &s) {
  return std::string_view(s.data(), s.size());
}

// ON-LABEL: cir.func dso_local @_Z14pos_fbstr_len_RKN5folly14basic_fbstringIcNSt3__111char_traitsIcEENS1_9allocatorIcEENS_13fbstring_coreIcEEEE
// ON: cir.call @{{.*}}basic_string_view{{.*}}.nochk(
std::string_view pos_fbstr_len_(const folly::fbstring &s) {
  return std::string_view(s.data(), s.length());
}

// ON-LABEL: cir.func dso_local @_Z10pos_fbvec_RKN5folly8fbvectorIcNSt3__19allocatorIcEEEE
// ON: cir.call @{{.*}}basic_string_view{{.*}}.nochk(
std::string_view pos_fbvec_(const folly::fbvector<char> &v) {
  return std::string_view(v.data(), v.size());
}

// ON-LABEL: cir.func dso_local @_Z10pos_smvec_RKN5folly12small_vectorIcLm16EEE
// ON: cir.call @{{.*}}basic_string_view{{.*}}.nochk(
std::string_view pos_smvec_(const folly::small_vector<char, 16> &v) {
  return std::string_view(v.data(), v.size());
}

// ON-LABEL: cir.func dso_local @_Z13pos_std_ivec_RKNSt3__114inplace_vectorIcLm16EEE
// ON: cir.call @{{.*}}basic_string_view{{.*}}.nochk(
std::string_view pos_std_ivec_(const std::inplace_vector<char, 16> &v) {
  return std::string_view(v.data(), v.size());
}

// ON-LABEL: cir.func dso_local @_Z14pos_cuda_ivec_RKN4cuda3std3__414inplace_vectorIcLm16EEE
// ON: cir.call @{{.*}}basic_string_view{{.*}}.nochk(
std::string_view pos_cuda_ivec_(const cuda::std::inplace_vector<char, 16> &v) {
  return std::string_view(v.data(), v.size());
}

// 2. Negatives: non-owning `folly::Range`, user struct, and raw `size_t` stay
//    checked (must NOT redirect to `.nochk`)!
// ON-LABEL: cir.func dso_local @_Z10neg_range_RKN5folly5RangeIPKcEE
// ON-NOT: .nochk
// ON: cir.call @{{.*}}basic_string_view
std::string_view neg_range_(const folly::Range<const char *> &r) {
  return std::string_view(r.data(), r.size());
}

// ON-LABEL: cir.func dso_local @_Z9neg_user_RK7UserBuf
// ON-NOT: .nochk
// ON: cir.call @{{.*}}basic_string_view
std::string_view neg_user_(const UserBuf &u) {
  return std::string_view(u.data(), u.size());
}

// ON-LABEL: cir.func dso_local @_Z8neg_raw_PKcm
// ON-NOT: .nochk
// ON: cir.call @{{.*}}basic_string_view
std::string_view neg_raw_(const char *p, size_t n) {
  return std::string_view(p, n);
}

// OFF-LABEL: cir.func dso_local @_Z13pos_fbstr_sz_
// OFF-NOT: .nochk
