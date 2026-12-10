// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -clangir-loop-opt=bounds %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `LoopContainerAdapter::getStdBitsetSizeExtent` recognizes constant
// loop bounds from `std::array<T, N>::max_size()` (including `array<T, 0>`),
// `cuda::std::array<T, N>::max_size()`, `std::inplace_vector<T, N>::capacity()`
// / `max_size()` (C++26 `static constexpr`), and
// `cuda::std::inplace_vector<T, N>::capacity()` / non-static `max_size()`,
// hoisting each bound call before `cir.for : cond` while keeping explicit
// specializations and user types inside `cir.for : cond`.

using size_t = __SIZE_TYPE__;

struct Bad {};

namespace std {
inline namespace __1 {
template <class T, size_t N> struct array {
  T elems_[N];
  size_t max_size() const noexcept;
};
template <class T> struct array<T, 0> {
  size_t max_size() const noexcept;
};
template <> struct array<Bad, 4> {
  Bad elems_[4];
  size_t max_size() const noexcept;
};

template <class T, size_t N> class inplace_vector {
  size_t sz_;
  T data_[N];

public:
  static size_t capacity() noexcept;
  static size_t max_size() noexcept;
};
} // namespace __1
} // namespace std

namespace cuda {
namespace std {
inline namespace __4 {
template <class T, size_t N> struct array {
  T elems_[N];
  size_t max_size() const noexcept;
};
template <class T, size_t N> class inplace_vector {
  size_t sz_;
  T data_[N];

public:
  static size_t capacity() noexcept;
  size_t max_size() const noexcept;
};
} // namespace __4
} // namespace std
} // namespace cuda

struct UserVec {
  static size_t capacity() noexcept;
};

// 1. Positive: `std::array<int, 4>::max_size()` hoisted before `cir.for`!
// ON-LABEL: cir.func dso_local @_Z22pos_std_array_max_size
// ON: 8max_sizeEv
// ON: cir.for : cond
// ON-NOT: 8max_sizeEv
// ON: cir.return
int pos_std_array_max_size(const std::array<int, 4> &a, const int *p) {
  int s = 0;
  for (size_t i = 0; i < a.max_size(); ++i)
    s += p[i];
  return s;
}

// 2. Positive: `std::array<int, 0>::max_size()` (standard zero-size partial
//    specialization) hoisted before `cir.for`!
// ON-LABEL: cir.func dso_local @_Z22pos_std_array0_max_sz_
// ON: 8max_sizeEv
// ON: cir.for : cond
// ON-NOT: 8max_sizeEv
// ON: cir.return
int pos_std_array0_max_sz_(const std::array<int, 0> &a, const int *p) {
  int s = 0;
  for (size_t i = 0; i < a.max_size(); ++i)
    s += p[i];
  return s;
}

// 3. Positive: `cuda::std::array<int, 3>::max_size()` hoisted before `cir.for`!
// ON-LABEL: cir.func dso_local @_Z23pos_cuda_array_max_size
// ON: 8max_sizeEv
// ON: cir.for : cond
// ON-NOT: 8max_sizeEv
// ON: cir.return
int pos_cuda_array_max_size(const cuda::std::array<int, 3> &a, const int *p) {
  int s = 0;
  for (size_t i = 0; i < a.max_size(); ++i)
    s += p[i];
  return s;
}

// 4. Positive: C++26 static `std::inplace_vector<int, 4>::capacity()` hoisted!
// ON-LABEL: cir.func dso_local @_Z16pos_std_ivec_cap
// ON: 8capacityEv
// ON: cir.for : cond
// ON-NOT: 8capacityEv
// ON: cir.return
int pos_std_ivec_cap(const std::inplace_vector<int, 4> &v, const int *p) {
  int s = 0;
  for (size_t i = 0; i < v.capacity(); ++i)
    s += p[i];
  return s;
}

// 5. Positive: C++26 static `std::inplace_vector<int, 3>::max_size()` hoisted!
// ON-LABEL: cir.func dso_local @_Z16pos_std_ivec_maxPKi
// ON: 8max_sizeEv
// ON: cir.for : cond
// ON-NOT: 8max_sizeEv
// ON: cir.return
int pos_std_ivec_max(const int *p) {
  int s = 0;
  for (size_t i = 0; i < std::inplace_vector<int, 3>::max_size(); ++i)
    s += p[i];
  return s;
}

// 6. Positive: `cuda::std::inplace_vector<int, 2>::capacity()` & non-static
//    `max_size()` both hoisted before their respective `cir.for`!
// ON-LABEL: cir.func dso_local @_Z13pos_cuda_ivec
// ON: 8capacityEv
// ON: cir.for : cond
// ON-NOT: 8capacityEv
// ON: 8max_sizeEv
// ON: cir.for : cond
// ON-NOT: 8max_sizeEv
// ON: cir.return
int pos_cuda_ivec(const cuda::std::inplace_vector<int, 2> &v, const int *p) {
  int s = 0;
  for (size_t i = 0; i < v.capacity(); ++i)
    s += p[i];
  for (size_t i = 0; i < v.max_size(); ++i)
    s += p[i];
  return s;
}

// 7. Negative: explicit specialization `std::array<Bad, 4>` stays in `cond`!
// ON-LABEL: cir.func dso_local @_Z17neg_explicit_spec
// ON: cir.for : cond
// ON: 8max_sizeEv
int neg_explicit_spec(const std::array<Bad, 4> &a, const int *p) {
  int s = 0;
  for (size_t i = 0; i < a.max_size(); ++i)
    s += p[i];
  return s;
}

// 8. Negative: user type `UserVec::capacity()` stays in `cond`!
// ON-LABEL: cir.func dso_local @_Z12neg_user_vecPKi
// ON: cir.for : cond
// ON: 8capacityEv
int neg_user_vec(const int *p) {
  int s = 0;
  for (size_t i = 0; i < UserVec::capacity(); ++i)
    s += p[i];
  return s;
}

// OFF-LABEL: cir.func dso_local @_Z22pos_std_array_max_size
// OFF: cir.for : cond
// OFF: 8max_sizeEv
