// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_86 -target-feature +ptx72 -fnative-half-type \
// RUN:   -fclangir -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_86 -target-feature +ptx72 -fnative-half-type \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=OGCG

// Verifies NVPTX uniform loads (`__nvvm_ldu_*`), FP16 `__nvvm_ldg_{h,h2}`, and
// native-half FP16 math intrinsics (`ex2_approx`, `ff2f16x2`, `fma`, `fmax`,
// `fmin`) match classic CodeGen.

typedef int int4 __attribute__((ext_vector_type(4)));
typedef float float2 __attribute__((ext_vector_type(2)));
typedef __fp16 half2 __attribute__((ext_vector_type(2)));

__attribute__((global)) void ldu_ldg_kernel(const int *ip, const int4 *i4p,
                                            const float2 *f2p, const double *dp,
                                            const __fp16 *hp, const half2 *h2p,
                                            int *iout, float *fout,
                                            __fp16 *hout, half2 *h2out) {
  iout[0] = __nvvm_ldu_i(ip);
  int4 v4 = __nvvm_ldu_i4(i4p);
  iout[1] = v4[0];
  float2 f2 = __nvvm_ldu_f2(f2p);
  fout[0] = f2[0] + (float)__nvvm_ldu_d(dp);
  hout[0] = __nvvm_ldg_h(hp);
  hout[1] = __nvvm_ldu_h(hp);
  h2out[0] = __nvvm_ldg_h2(h2p);
  h2out[1] = __nvvm_ldu_h2(h2p);
}

__attribute__((global)) void half_math_kernel(const __fp16 *ap,
                                              const __fp16 *bp,
                                              const __fp16 *cp, half2 va,
                                              half2 vb, half2 vc, float f1,
                                              float f2, __fp16 *hout,
                                              half2 *h2out) {
  __fp16 a = *ap, b = *bp, c = *cp;
  int i = 0, j = 0;
  hout[i++] = __nvvm_ex2_approx_f16(a);
  h2out[j++] = __nvvm_ex2_approx_f16x2(va);
  h2out[j++] = __nvvm_ff2f16x2_rn(f1, f2);
  h2out[j++] = __nvvm_ff2f16x2_rz_relu(f1, f2);
  hout[i++] = __nvvm_fma_rn_f16(a, b, c);
  h2out[j++] = __nvvm_fma_rn_ftz_relu_f16x2(va, vb, vc);
  hout[i++] = __nvvm_fma_rn_sat_f16(a, b, c);
  hout[i++] = __nvvm_fmax_f16(a, b);
  h2out[j++] = __nvvm_fmax_ftz_nan_xorsign_abs_f16x2(va, vb);
  hout[i++] = __nvvm_fmin_f16(a, b);
  h2out[j++] = __nvvm_fmin_nan_xorsign_abs_f16x2(va, vb);
}

// CHECK-LABEL: define{{.*}}@_Z14ldu_ldg_kernel
// CHECK: call i32 @llvm.nvvm.ldu.global.i.i32.p0(ptr {{.*}}, i32 4)
// CHECK: call <4 x i32> @llvm.nvvm.ldu.global.i.v4i32.p0(ptr {{.*}}, i32 16)
// CHECK: call <2 x float> @llvm.nvvm.ldu.global.f.v2f32.p0(ptr {{.*}}, i32 8)
// CHECK: call double @llvm.nvvm.ldu.global.f.f64.p0(ptr {{.*}}, i32 8)
// CHECK: load half, ptr addrspace(1) {{.*}}, align 2, !invariant.load
// CHECK: call half @llvm.nvvm.ldu.global.f.f16.p0(ptr {{.*}}, i32 2)
// CHECK: load <2 x half>, ptr addrspace(1) {{.*}}, align 4, !invariant.load
// CHECK: call <2 x half> @llvm.nvvm.ldu.global.f.v2f16.p0(ptr {{.*}}, i32 4)

// CHECK-LABEL: define{{.*}}@_Z16half_math_kernel
// CHECK: call half @llvm.nvvm.ex2.approx.f16(half
// CHECK: call <2 x half> @llvm.nvvm.ex2.approx.v2f16(<2 x half>
// CHECK: call <2 x half> @llvm.nvvm.ff2f16x2.rn(float {{.*}}, float
// CHECK: call <2 x half> @llvm.nvvm.ff2f16x2.rz.relu(float {{.*}}, float
// CHECK: call half @llvm.nvvm.fma.rn.f16(half {{.*}}, half {{.*}}, half
// CHECK: call <2 x half> @llvm.nvvm.fma.rn.ftz.relu.f16x2(<2 x half> {{.*}}, <2 x half> {{.*}}, <2 x half>
// CHECK: call half @llvm.nvvm.fma.rn.sat.f16(half {{.*}}, half {{.*}}, half
// CHECK: call half @llvm.nvvm.fmax.f16(half {{.*}}, half
// CHECK: call <2 x half> @llvm.nvvm.fmax.ftz.nan.xorsign.abs.f16x2(<2 x half> {{.*}}, <2 x half>
// CHECK: call half @llvm.nvvm.fmin.f16(half {{.*}}, half
// CHECK: call <2 x half> @llvm.nvvm.fmin.nan.xorsign.abs.f16x2(<2 x half> {{.*}}, <2 x half>

// OGCG-LABEL: define{{.*}}@_Z14ldu_ldg_kernel
// OGCG: call i32 @llvm.nvvm.ldu.global.i.i32.p0(ptr {{.*}}, i32 4)
// OGCG: call <4 x i32> @llvm.nvvm.ldu.global.i.v4i32.p0(ptr {{.*}}, i32 16)
// OGCG: call {{(contract )?}}<2 x half> @llvm.nvvm.ldu.global.f.v2f16.p0(ptr {{.*}}, i32 4)
// OGCG-LABEL: define{{.*}}@_Z16half_math_kernel
// OGCG: call {{(contract )?}}half @llvm.nvvm.ex2.approx.f16(
// OGCG: call {{(contract )?}}<2 x half> @llvm.nvvm.ff2f16x2.rn(
// OGCG: call {{(contract )?}}<2 x half> @llvm.nvvm.fma.rn.ftz.relu.f16x2(
// OGCG: call {{(contract )?}}<2 x half> @llvm.nvvm.fmin.nan.xorsign.abs.f16x2(
