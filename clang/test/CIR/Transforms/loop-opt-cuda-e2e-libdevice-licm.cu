// RUN: %clang_cc1 -x cuda -fcuda-is-device -triple nvptx64-nvidia-cuda -O2 -fclangir -emit-cir -mllvm -clangir-loop-opt=licm %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -x cuda -fcuda-is-device -triple nvptx64-nvidia-cuda -O2 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
// RUN: %clang_cc1 -x cuda -fcuda-is-device -triple nvptx64-nvidia-cuda -O2 -fno-builtin -fclangir -emit-cir -mllvm -clangir-loop-opt=licm %s -o - | FileCheck %s --check-prefix=NOBUILTIN
//
// End-to-end CUDA device test verifying `LoopAnalysis.cpp::isPureScalarMathCall`
// hoists verified pure scalar CUDA `libdevice.10.bc` calls out of counted GPU
// loops under real `-x cuda -fcuda-is-device` compilation (where CIRGen stamps
// `convergent` on every device call site by default), while keeping unknown
// convergent device functions, defined convergent functions, and `-fno-builtin`
// calls strictly inside the loop.

extern "C" {
__attribute__((device)) float __nv_sinf(float);
__attribute__((device)) float __nv_expf(float);
__attribute__((device)) float __nv_erff(float);
__attribute__((device)) float __nv_norm3df(float, float, float);
__attribute__((device)) float __nv_j0f(float);
__attribute__((device)) double __nv_cospi(double);
__attribute__((device)) float user_convergent_op(float);
}

// 1. Positive: all 6 real CUDA libdevice calls hoist before `cir.for` despite
//    default `-fconvergent-functions` attributes, AND drop `convergent` on the
//    hoisted call clones so the emitted IR is self-describing.
// ON-DAG: #[[NOCONV:fn_attr[0-9]*]] = #cir<extra({nothrow = #cir.nothrow})>
// ON-DAG: #[[CONV:fn_attr[0-9]*]] = #cir<extra({convergent = #cir.convergent, nothrow = #cir.nothrow})>
// ON-LABEL: cir.func dso_local @_Z16cuda_hoist_e2e_fPfiffd(
// ON-DAG: cir.call @__nv_sinf{{.*}}extra(#[[NOCONV]])
// ON-DAG: cir.call @__nv_expf{{.*}}extra(#[[NOCONV]])
// ON-DAG: cir.call @__nv_erff{{.*}}extra(#[[NOCONV]])
// ON-DAG: cir.call @__nv_norm3df{{.*}}extra(#[[NOCONV]])
// ON-DAG: cir.call @__nv_j0f{{.*}}extra(#[[NOCONV]])
// ON-DAG: cir.call @__nv_cospi{{.*}}extra(#[[NOCONV]])
// ON: cir.for : cond {
// ON-NOT: cir.call @__nv_
// ON: cir.return
//
// OFF-LABEL: cir.func dso_local @_Z16cuda_hoist_e2e_fPfiffd(
// OFF: cir.for : cond {
// OFF: cir.call @__nv_sinf
//
// NOBUILTIN-LABEL: cir.func dso_local @_Z16cuda_hoist_e2e_fPfiffd(
// NOBUILTIN: cir.for : cond {
// NOBUILTIN: cir.call @__nv_sinf
__attribute__((device)) void cuda_hoist_e2e_f(float *out, int n, float x,
                                              float y, double d) {
  for (int i = 0; i < n; ++i) {
    float v = __nv_sinf(x) + __nv_expf(y) + __nv_erff(x) +
              __nv_norm3df(x, y, 1.0f) + __nv_j0f(x) + (float)__nv_cospi(d);
    out[i] = v;
  }
}

// 2. Negative: an unknown convergent device function (`user_convergent_op`)
//    MUST stay inside `cir.for` and keep its `convergent` attribute!
// ON-LABEL: cir.func dso_local @_Z17cuda_keep_user_opPfif(
// ON-NOT: cir.call @user_convergent_op
// ON: cir.for : cond {
// ON: cir.call @user_convergent_op{{.*}}extra(#[[CONV]])
__attribute__((device)) void cuda_keep_user_op(float *out, int n, float x) {
  for (int i = 0; i < n; ++i)
    out[i] = user_convergent_op(x);
}
