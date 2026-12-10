// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `LibcxxRedundantChecks` drops proven redundant bounds/non-empty
// checks on `std::inplace_vector<T, N>` and `cuda::std::inplace_vector<T, N>`
// (`at`, `operator[]`, `front`, `back`, `pop_back`), while keeping unguarded
// accesses and zero-capacity `inplace_vector<T, 0>` checked.

using size_t = __SIZE_TYPE__;

#define _LIBCPP_ASSERT(expression, message)                                    \
  (__builtin_expect(static_cast<bool>(expression), 1)                          \
       ? (void)0                                                               \
       : __builtin_verbose_trap("libc++", "assertion " #expression             \
                                          " failed: " message "\n"))
#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(e, m) _LIBCPP_ASSERT(e, m)

namespace std {
[[noreturn]] void __throw_out_of_range(const char *);
[[noreturn]] void __libcpp_verbose_abort(const char *, ...);

template <class T, size_t N> class inplace_vector {
  T __data_[N == 0 ? 1 : N];
  size_t __size_ = 0;

public:
  size_t size() const noexcept { return __size_; }
  bool empty() const noexcept { return __size_ == 0; }
  const T &at(size_t i) const {
    if (i >= this->size())
      __throw_out_of_range("inplace_vector::at");
    return __data_[i];
  }
  const T &operator[](size_t i) const {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(i < this->size(),
                                        "vector[] index out of bounds");
    return __data_[i];
  }
  const T &front() const {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!this->empty(),
                                        "front() called on an empty vector");
    return __data_[0];
  }
  void pop_back() {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !this->empty(), "vector::pop_back called on an empty vector");
    --__size_;
  }
};
} // namespace std

namespace cuda {
namespace std {
inline namespace __4 {

[[noreturn]] void __throw_out_of_range(const char *);
[[noreturn]] void __libcpp_verbose_abort(const char *, ...);

template <class T, size_t N> class inplace_vector {
  T __data_[N == 0 ? 1 : N];
  size_t __size_ = 0;

public:
  size_t size() const noexcept { return __size_; }
  bool empty() const noexcept { return __size_ == 0; }
  const T &at(size_t i) const {
    if (i >= this->size())
      __throw_out_of_range("inplace_vector::at");
    return __data_[i];
  }
  const T &back() const {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!this->empty(),
                                        "back() called on an empty vector");
    return __data_[__size_ - 1];
  }
};

} // namespace __4
} // namespace std
} // namespace cuda

// 1. Positive: guarded `std::inplace_vector<int, 8>` `at`, `operator[]`,
//    `front`, and `pop_back` route to `.nochk` clones!
// ON-LABEL: cir.func dso_local @_Z22std_inplace_vec_checksRSt14inplace_vectorIiLm8EEm(
// ON: cir.call @_ZNKSt14inplace_vectorIiLm8EE2atEm.nochk(
// ON: cir.call @_ZNKSt14inplace_vectorIiLm8EEixEm.nochk(
// ON: cir.call @_ZNKSt14inplace_vectorIiLm8EE5frontEv.nochk(
// ON: cir.call @_ZNSt14inplace_vectorIiLm8EE8pop_backEv.nochk(
// ON: cir.return
int std_inplace_vec_checks(std::inplace_vector<int, 8> &v, size_t i) {
  int acc = 0;
  if (i < v.size()) {
    acc += v.at(i);
    acc += v[i];
  }
  if (!v.empty()) {
    acc += v.front();
    v.pop_back();
  }
  return acc;
}

// 2. Positive: guarded `cuda::std::inplace_vector<int, 8>` `at` and `back`
//    route to `.nochk` clones!
// ON-LABEL: cir.func dso_local @_Z23cuda_inplace_vec_checksRKN4cuda3std3__414inplace_vectorIiLm8EEEm(
// ON: cir.call @_ZNK4cuda3std3__414inplace_vectorIiLm8EE2atEm.nochk(
// ON: cir.call @_ZNK4cuda3std3__414inplace_vectorIiLm8EE4backEv.nochk(
// ON: cir.return
int cuda_inplace_vec_checks(const cuda::std::inplace_vector<int, 8> &v,
                            size_t i) {
  int acc = 0;
  if (i < v.size())
    acc += v.at(i);
  if (!v.empty())
    acc += v.back();
  return acc;
}

// 3. Negative: zero-capacity `cuda::std::inplace_vector<int, 0>::at(i)` and
//    unguarded `std::inplace_vector<int, 8>::at(i)` stay checked!
// ON-LABEL: cir.func dso_local @_Z21cuda_inplace_vec_zeroRKN4cuda3std3__414inplace_vectorIiLm0EEEm(
// ON-NOT: .nochk
// ON: cir.call @_ZNK4cuda3std3__414inplace_vectorIiLm0EE2atEm(
// ON: cir.return
int cuda_inplace_vec_zero(const cuda::std::inplace_vector<int, 0> &v,
                          size_t i) {
  if (i < v.size())
    return v.at(i);
  return 0;
}

// ON-LABEL: cir.func dso_local @_Z23std_inplace_vec_unguardRKSt14inplace_vectorIiLm8EEm(
// ON-NOT: .nochk
// ON: cir.call @_ZNKSt14inplace_vectorIiLm8EE2atEm(
// ON: cir.return
int std_inplace_vec_unguard(const std::inplace_vector<int, 8> &v, size_t i) {
  return v.at(i);
}

// OFF-NOT: .nochk
