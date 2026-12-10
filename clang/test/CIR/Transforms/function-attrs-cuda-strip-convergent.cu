// RUN: %clang_cc1 -x cuda -fcuda-is-device -triple nvptx64-nvidia-cuda -O2 -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --cir-function-attrs | FileCheck %s --check-prefix=ON
// RUN: FileCheck %s --check-prefix=RAW --input-file=%t.cir
// RUN: %clang_cc1 -x cuda -fcuda-is-device -triple nvptx64-nvidia-cuda -O2 -fno-builtin -fclangir -emit-cir %s -o %t.nb.cir
// RUN: cir-opt %t.nb.cir --cir-function-attrs | FileCheck %s --check-prefix=NOBUILTIN
//
// End-to-end CUDA device test verifying `--cir-function-attrs` strips the
// default `-fconvergent-functions` `convergent` attribute from verified
// non-convergent CUDA `libdevice.10.bc` declarations and their direct call
// sites (`__nv_sinf`, `__nv_j0f`, `__nv_sincosf`, `__nv_normf`), while
// preserving `convergent` on unknown device declarations (`user_convergent_op`)
// and under `-fno-builtin`.

extern "C" {
__attribute__((device)) float __nv_sinf(float);
__attribute__((device)) float __nv_j0f(float);
__attribute__((device)) void __nv_sincosf(float, float *, float *);
__attribute__((device)) float __nv_normf(int, const float *);
__attribute__((device)) float user_convergent_op(float);
}

// Verify raw CIRGen output actually carries `convergent` before the pass runs.
// RAW: convergent

// Under `--cir-function-attrs`, verified libdevice call sites & decls drop
// `convergent`, while `user_convergent_op` keeps its `convergent` attr.
// ON-DAG: #[[NOCONV:fn_attr[0-9]*]] = #cir<extra({nothrow = #cir.nothrow})>
// ON-DAG: #[[CONV:fn_attr[0-9]*]] = #cir<extra({convergent = #cir.convergent, nothrow = #cir.nothrow})>
// ON-DAG: #[[D_USER:fn_attr[0-9]*]] = #cir<extra({convergent = #cir.convergent, "no-trapping-math" = "true",{{.*}}})>
// ON-DAG: #[[D_NORM:fn_attr[0-9]*]] = #cir<extra({memory = array<i32: 0, 1, 0, 0>,{{.*}}nocallback, nofree, norecurse, nosync, nothrow = #cir.nothrow,{{.*}}willreturn})>
// ON-DAG: #[[D_OUT:fn_attr[0-9]*]] = #cir<extra({memory = array<i32: 0, 2, 0, 0>,{{.*}}nocallback, nofree, norecurse, nosync, nothrow = #cir.nothrow,{{.*}}willreturn})>
// ON-DAG: #[[D_PURE:fn_attr[0-9]*]] = #cir<extra({memory = array<i32: 0, 0, 0, 0>,{{.*}}nocallback, nofree, norecurse, nosync, nothrow = #cir.nothrow,{{.*}}willreturn})>
// ON-LABEL: cir.func dso_local @_Z13cuda_strip_fnfiPKfPfS1_(
// ON: cir.call @__nv_sinf{{.*}}extra(#[[NOCONV]])
// ON: cir.call @__nv_j0f{{.*}}extra(#[[NOCONV]])
// ON: cir.call @__nv_sincosf{{.*}}extra(#[[NOCONV]])
// ON: cir.call @__nv_normf{{.*}}extra(#[[NOCONV]])
// ON: cir.call @user_convergent_op{{.*}}extra(#[[CONV]])
// ON: cir.func private @user_convergent_op({{.*}}) -> !cir.float extra(#[[D_USER]])
// ON: cir.func private @__nv_normf({{.*}}) -> !cir.float extra(#[[D_NORM]])
// ON: cir.func private @__nv_sincosf({{.*}}) extra(#[[D_OUT]])
// ON: cir.func private @__nv_j0f({{.*}}) -> !cir.float extra(#[[D_PURE]])
// ON: cir.func private @__nv_sinf({{.*}}) -> !cir.float extra(#[[D_PURE]])
//
// Under `-fno-builtin`, every call site keeps `convergent`.
// NOBUILTIN: #[[NB_CONV:fn_attr[0-9]*]] = #cir<extra({convergent = #cir.convergent,{{.*}}nothrow = #cir.nothrow})>
// NOBUILTIN-LABEL: cir.func dso_local @_Z13cuda_strip_fnfiPKfPfS1_(
// NOBUILTIN: cir.call @__nv_sinf{{.*}}extra(#[[NB_CONV]])
// NOBUILTIN: cir.call @user_convergent_op{{.*}}extra(#[[NB_CONV]])
__attribute__((device)) float cuda_strip_fn(float x, int n, const float *p,
                                            float *s, float *c) {
  float a = __nv_sinf(x);
  float b = __nv_j0f(x);
  __nv_sincosf(x, s, c);
  float d = __nv_normf(n, p);
  float e = user_convergent_op(x);
  return a + b + d + e;
}
