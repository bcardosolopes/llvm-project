// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -clangir-loop-opt=bounds,parallel,licm,census -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o %t.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck %s --check-prefix=ON --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir
//
// Verifies `LoopContainerAdapter.cpp` recognizes C++26
// `std::inplace_vector<T, N>` and CUDA CCCL `cuda::std::inplace_vector<T, N>`
// (`N > 0`) as `ContainerFamily::SmallVector` (inline-buffered sequence):
// Positive:
// 1. Two distinct local `std::inplace_vector<float, 32>` objects: `size()`
//    hoists and loop is marked parallel.
// 2. Two distinct local `cuda::std::inplace_vector<float, 16>` objects:
//    `size()` hoists and loop is marked parallel.
// 3. Two distinct `cuda::std::inplace_vector<int, 8>` struct fields: parallel.
// 4. Read-only reduction over `const cuda::std::inplace_vector<float, 16> &`:
//    `size()` hoists before the loop.
// Negative:
// 5. Zero-capacity `std::inplace_vector<float, 0>`: rejected (`bound-not-invariant`).
// 6. Explicit specialization `std::inplace_vector<CustomTag, 8>`: rejected.
// 7. Two `std::inplace_vector<float, 32> &` params: may alias -> NOT parallel.
// 8. Nested `std::inplace_vector<std::inplace_vector<int, 4>, 4>`: inner inline
//    buffer lives inside outer buffer -> NOT parallel.
// 9. Mutating `push_back` loop: `bound-container-may-change` -> NOT hoisted.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class T, size_t N> class inplace_vector {
  T __data_[N == 0 ? 1 : N];
  size_t __size_;

public:
  inplace_vector(size_t n) noexcept;
  ~inplace_vector();
  size_t size() const noexcept;
  bool empty() const noexcept;
  T *data() noexcept;
  const T *data() const noexcept;
  T &operator[](size_t i) noexcept;
  const T &operator[](size_t i) const noexcept;
  void push_back(const T &v);
};

struct CustomTag {};
template <> class inplace_vector<CustomTag, 8> {
  int __x[8];

public:
  size_t size() const noexcept;
  int &operator[](size_t i) noexcept;
};
} // namespace __1
} // namespace std

namespace cuda {
namespace std {
inline namespace __4 {
template <class T, size_t N> class inplace_vector {
  T __data_[N == 0 ? 1 : N];
  size_t __size_;

public:
  inplace_vector(size_t n) noexcept;
  ~inplace_vector();
  size_t size() const noexcept;
  bool empty() const noexcept;
  T *data() noexcept;
  const T *data() const noexcept;
  T &operator[](size_t i) noexcept;
  const T &operator[](size_t i) const noexcept;
};
} // namespace __4
} // namespace std
} // namespace cuda

// 1. Positive: two distinct local `std::inplace_vector<float, 32>` objects!
// REMARK: "func":"_Z20std_local_two_inplacv"{{.*}}"raised":true
// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: iterations touch disjoint memory: marked parallel
// ON-LABEL: cir.func dso_local @_Z20std_local_two_inplacv
// ON: cir.call @_ZNKSt3__114inplace_vectorIfLm32EE4sizeEv
// ON: cir.for : cond {
// ON-NOT: 4sizeEv
// ON: cir.return
float std_local_two_inplac() {
  std::inplace_vector<float, 32> a(16);
  std::inplace_vector<float, 32> b(16);
  float *ap = a.data();
  float *bp = b.data();
  for (size_t i = 0; i < a.size(); ++i)
    bp[i] = ap[i] + 1.0f;
  return bp[15];
}

// 2. Positive: two distinct local `cuda::std::inplace_vector<float, 16>`!
// REMARK: "func":"_Z21cuda_local_two_inplacv"{{.*}}"raised":true
// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: iterations touch disjoint memory: marked parallel
// ON-LABEL: cir.func dso_local @_Z21cuda_local_two_inplacv
// ON: cir.call @_ZNK4cuda3std3__414inplace_vectorIfLm16EE4sizeEv
// ON: cir.for : cond {
// ON-NOT: 4sizeEv
// ON: cir.return
float cuda_local_two_inplac() {
  cuda::std::inplace_vector<float, 16> a(8);
  cuda::std::inplace_vector<float, 16> b(8);
  float *ap = a.data();
  float *bp = b.data();
  for (size_t i = 0; i < a.size(); ++i)
    bp[i] = ap[i] * 2.0f;
  return bp[7];
}

// 3. Positive: two distinct `cuda::std::inplace_vector<int, 8>` struct fields!
struct Pair {
  cuda::std::inplace_vector<int, 8> a;
  cuda::std::inplace_vector<int, 8> b;
};
// REMARK: "func":"_Z17cuda_struct_fieldR4Pair"{{.*}}"raised":true
// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: iterations touch disjoint memory: marked parallel
int cuda_struct_field(Pair &pair) {
  int *ap = pair.a.data();
  int *bp = pair.b.data();
  for (size_t i = 0; i < 8; ++i)
    bp[i] = ap[i] + 1;
  return bp[7];
}

// 4. Positive: read-only reduction over `const cuda::std::inplace_vector &`!
// REMARK: "func":"_Z14cuda_readonly_RKN4cuda3std3__414inplace_vectorIfLm16EEE"{{.*}}"raised":true
// REMARK: remark: moved the loop bound out of the condition
// ON-LABEL: cir.func dso_local @_Z14cuda_readonly_RKN4cuda3std3__414inplace_vectorIfLm16EEE
// ON: cir.call @_ZNK4cuda3std3__414inplace_vectorIfLm16EE4sizeEv
// ON: cir.for : cond {
// ON-NOT: 4sizeEv
// ON: cir.return
float cuda_readonly_(const cuda::std::inplace_vector<float, 16> &v) {
  float sum = 0.0f;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v[i];
  return sum;
}

// 5. Negative: zero-capacity `std::inplace_vector<float, 0>` rejected!
// REMARK: "func":"_Z16neg_zero_cap_vecRKNSt3__114inplace_vectorIfLm0EEE"{{.*}}"raised":false,"reason":"bound-not-invariant"
float neg_zero_cap_vec(const std::inplace_vector<float, 0> &v) {
  float sum = 0.0f;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v[i];
  return sum;
}

// 6. Negative: explicit specialization `std::inplace_vector<CustomTag, 8>`!
// REMARK: "func":"_Z17neg_explicit_specRNSt3__114inplace_vectorINS_9CustomTagELm8EEE"{{.*}}"raised":false,"reason":"bound-not-invariant"
int neg_explicit_spec(std::inplace_vector<std::CustomTag, 8> &v) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v[i];
  return sum;
}

// 7. Negative: two reference parameters may alias -> NOT parallel!
// REMARK: "func":"_Z14neg_two_paramsRNSt3__114inplace_vectorIfLm32EEERKS1_"{{.*}}"raised":true
// REMARK: remark: not marked parallel: a dependence between iterations
float neg_two_params(std::inplace_vector<float, 32> &dst,
                     const std::inplace_vector<float, 32> &src) {
  float *dp = dst.data();
  const float *sp = src.data();
  for (size_t i = 0; i < 8; ++i)
    dp[i] = sp[i] + 1.0f;
  return dp[7];
}

// 8. Negative: nested `inplace_vector<inplace_vector<int, 4>, 4>` -> NOT parallel!
// REMARK: "func":"_Z10neg_nestedRNSt3__114inplace_vectorINS0_IiLm4EEELm4EEE"{{.*}}"raised":true
// REMARK: remark: not marked parallel: a dependence between iterations
int neg_nested(std::inplace_vector<std::inplace_vector<int, 4>, 4> &v) {
  char *op = reinterpret_cast<char *>(v.data());
  char *ip = reinterpret_cast<char *>(v[0].data());
  for (size_t i = 0; i < 4; ++i)
    op[i] = ip[i] + 1;
  return op[3];
}

// 9. Negative: mutating `push_back` loop -> NOT hoisted!
// REMARK: "func":"_Z17neg_mutating_loopRNSt3__114inplace_vectorIfLm32EEEf"{{.*}}"raised":false,"reason":"bound-container-may-change"
void neg_mutating_loop(std::inplace_vector<float, 32> &v, float x) {
  for (size_t i = 0; i < v.size(); ++i)
    v.push_back(x);
}

// OFF-LABEL: cir.func dso_local @_Z20std_local_two_inplacv
// OFF: cir.for : cond {
// OFF: 4sizeEv
