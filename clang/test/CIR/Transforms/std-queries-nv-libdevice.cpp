// RUN: %clang_cc1 -std=c++20 -O1 -triple nvptx64-nvidia-cuda -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-models-audited=libc++ %s -o - | FileCheck %s --check-prefix=NVPTX
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-models-audited=libc++ %s -o - | FileCheck %s --check-prefix=HOST
// RUN: %clang_cc1 -std=c++20 -O1 -triple nvptx64-nvidia-cuda -fno-builtin -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-models-audited=libc++ %s -o - | FileCheck %s --check-prefix=NOBUILTIN
//
// Verifies `StdQueries.cpp::isKnownReadOnlyLibcDecl` recognizes mechanically-
// verified CUDA `libdevice.10.bc` pure scalar math (`__nv_expf`, `__nv_cospi`)
// and read-only L2-norm (`__nv_normf`) on NVPTX triples, while keeping host
// libc names (`strlen`) conservative on NVPTX, `__nv_*` conservative on host
// triples, and all builtins conservative under `-fno-builtin`. Also verifies
// POSIX `getpgrp()`.

namespace std {
inline namespace __1 {
using size_t = __SIZE_TYPE__;
template <class T> struct allocator {};
template <class T, class Alloc = allocator<T>> class vector {
  T *__b_, *__e_, *__c_;

public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  T *data() noexcept;
  bool empty() const noexcept;
};
} // namespace __1
} // namespace std

extern void escape(std::vector<float> &);
extern "C" {
float __nv_expf(float);
double __nv_cospi(double);
float __nv_normf(int, const float *);
std::size_t strlen(const char *);
int getpgrp(void);
}

// 1. Positive (NVPTX): `__nv_expf`, `__nv_cospi`, and `__nv_normf(0, v.data())`
//    neither mutate nor escape `v`, so `v.empty()` folds to `true` on NVPTX
//    (while staying unfolded on host triples and under `-fno-builtin`).
// NVPTX-LABEL: cir.func dso_local @_Z13pos_nv_devicefd
// NVPTX-NOT: 5emptyEv
// NVPTX: cir.return
// HOST-LABEL: cir.func dso_local @_Z13pos_nv_devicefd
// HOST: 5emptyEv
// NOBUILTIN-LABEL: cir.func dso_local @_Z13pos_nv_devicefd
// NOBUILTIN: 5emptyEv
bool pos_nv_device(float x, double y) {
  std::vector<float> v;
  escape(v);
  v.clear();
  float a = __nv_expf(x);
  double b = __nv_cospi(y);
  float c = __nv_normf(0, v.data());
  return (a + (float)b + c >= 0.0f) && v.empty();
}

// 2. Negative (NVPTX): host `strlen` is NOT modeled on NVPTX triples, so
//    escaped `v.empty()` MUST stay unfolded on NVPTX!
// NVPTX-LABEL: cir.func dso_local @_Z22neg_host_libc_on_nvptxPKc
// NVPTX: 5emptyEv
bool neg_host_libc_on_nvptx(const char *s) {
  std::vector<float> v;
  escape(v);
  v.clear();
  (void)strlen(s);
  return v.empty();
}

// 3. Positive (POSIX host): `getpgrp()` preserves escaped `v.empty()` folding
//    on Linux (and stays conservative on NVPTX and `-fno-builtin`)!
// HOST-LABEL: cir.func dso_local @_Z14pos_posix_pgrpv
// HOST-NOT: 5emptyEv
// HOST: cir.return
// NVPTX-LABEL: cir.func dso_local @_Z14pos_posix_pgrpv
// NVPTX: 5emptyEv
bool pos_posix_pgrp() {
  std::vector<float> v;
  escape(v);
  v.clear();
  (void)getpgrp();
  return v.empty();
}
