// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -target-feature +ptx80 -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -target-feature +ptx80 -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=OGCG

// Verifies NVPTX bar0 reductions (`__nvvm_bar0_{and,or,popc}`), Hopper `sm_90`
// cluster SREGs & cluster ops (`is_explicit_cluster`,
// `isspacep_shared_cluster`, `mapa`, `mapa_shared_cluster`, `getctarank`,
// `getctarank_shared_cluster`), and `fabs`/`abs_bf16`/`ex2_approx_ftz` match
// classic CodeGen.

__attribute__((global)) void bar0_kernel(int pred, int *out) {
  int i = 0;
  out[i++] = __nvvm_bar0_and(pred);
  out[i++] = __nvvm_bar0_or(pred);
  out[i++] = __nvvm_bar0_popc(pred);
}

__attribute__((global)) void cluster_kernel(long *out, void *ptr, unsigned u) {
  int i = 0;
  out[i++] = __nvvm_isspacep_shared_cluster(ptr);
  out[i++] = __nvvm_read_ptx_sreg_clusterid_x();
  out[i++] = __nvvm_read_ptx_sreg_clusterid_y();
  out[i++] = __nvvm_read_ptx_sreg_clusterid_z();
  out[i++] = __nvvm_read_ptx_sreg_clusterid_w();
  out[i++] = __nvvm_read_ptx_sreg_nclusterid_x();
  out[i++] = __nvvm_read_ptx_sreg_nclusterid_y();
  out[i++] = __nvvm_read_ptx_sreg_nclusterid_z();
  out[i++] = __nvvm_read_ptx_sreg_nclusterid_w();
  out[i++] = __nvvm_read_ptx_sreg_cluster_ctaid_x();
  out[i++] = __nvvm_read_ptx_sreg_cluster_ctaid_y();
  out[i++] = __nvvm_read_ptx_sreg_cluster_ctaid_z();
  out[i++] = __nvvm_read_ptx_sreg_cluster_ctaid_w();
  out[i++] = __nvvm_read_ptx_sreg_cluster_nctaid_x();
  out[i++] = __nvvm_read_ptx_sreg_cluster_nctaid_y();
  out[i++] = __nvvm_read_ptx_sreg_cluster_nctaid_z();
  out[i++] = __nvvm_read_ptx_sreg_cluster_nctaid_w();
  out[i++] = __nvvm_read_ptx_sreg_cluster_ctarank();
  out[i++] = __nvvm_read_ptx_sreg_cluster_nctarank();
  out[i++] = __nvvm_is_explicit_cluster();
  auto *sptr = (__attribute__((address_space(3))) void *)ptr;
  out[i++] = (long)__nvvm_mapa(ptr, u);
  out[i++] = (long)__nvvm_mapa_shared_cluster(sptr, u);
  out[i++] = __nvvm_getctarank(ptr);
  out[i++] = __nvvm_getctarank_shared_cluster(sptr);
}

__attribute__((global)) void math_kernel(float f, double d, _Float16 h,
                                         __bf16 b, float *fout, double *dout,
                                         _Float16 *hout, __bf16 *bout) {
  fout[0] = __nvvm_fabs_f(f);
  fout[1] = __nvvm_fabs_ftz_f(f);
  fout[2] = __nvvm_ex2_approx_ftz_f(f);
  dout[0] = __nvvm_fabs_d(d);
  hout[0] = __nvvm_fabs_f16(h);
  hout[1] = __nvvm_fabs_ftz_f16(h);
  bout[0] = __nvvm_abs_bf16(b);
}

// CHECK-LABEL: define{{.*}}@_Z11bar0_kerneliPi
// CHECK: call i1 @llvm.nvvm.barrier.cta.red.and.aligned.all(i32 0, i1
// CHECK: zext i1 {{.*}} to i32
// CHECK: call i1 @llvm.nvvm.barrier.cta.red.or.aligned.all(i32 0, i1
// CHECK: zext i1 {{.*}} to i32
// CHECK: call i32 @llvm.nvvm.barrier.cta.red.popc.aligned.all(i32 0, i1

// CHECK-LABEL: define{{.*}}@_Z14cluster_kernelPlPvj
// CHECK: call i1 @llvm.nvvm.isspacep.shared.cluster(ptr
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.clusterid.x()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.clusterid.y()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.clusterid.z()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.clusterid.w()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.nclusterid.x()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.nclusterid.y()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.nclusterid.z()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.nclusterid.w()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.cluster.ctaid.x()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.cluster.ctaid.y()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.cluster.ctaid.z()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.cluster.ctaid.w()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.cluster.nctaid.x()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.cluster.nctaid.y()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.cluster.nctaid.z()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.cluster.nctaid.w()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.cluster.ctarank()
// CHECK: call i32 @llvm.nvvm.read.ptx.sreg.cluster.nctarank()
// CHECK: call i1 @llvm.nvvm.is_explicit_cluster()
// CHECK: call ptr @llvm.nvvm.mapa(ptr
// CHECK: call ptr addrspace(7) @llvm.nvvm.mapa.shared.cluster(ptr addrspace(3)
// CHECK: call i32 @llvm.nvvm.getctarank(ptr
// CHECK: call i32 @llvm.nvvm.getctarank.shared.cluster(ptr addrspace(3)

// CHECK-LABEL: define{{.*}}@_Z11math_kernelfdDF16_DF16bPfPdPDF16_PDF16b
// CHECK: call float @llvm.nvvm.fabs.f32(float
// CHECK: call float @llvm.nvvm.fabs.ftz.f32(float
// CHECK: call float @llvm.nvvm.ex2.approx.ftz.f32(float
// CHECK: call double @llvm.fabs.f64(double
// CHECK: call half @llvm.nvvm.fabs.f16(half
// CHECK: call half @llvm.nvvm.fabs.ftz.f16(half
// CHECK: call bfloat @llvm.nvvm.fabs.bf16(bfloat

// OGCG-LABEL: define{{.*}}@_Z11bar0_kerneliPi
// OGCG: call i1 @llvm.nvvm.barrier.cta.red.and.aligned.all(i32 0, i1
// OGCG: call i1 @llvm.nvvm.barrier.cta.red.or.aligned.all(i32 0, i1
// OGCG: call i32 @llvm.nvvm.barrier.cta.red.popc.aligned.all(i32 0, i1
// OGCG-LABEL: define{{.*}}@_Z14cluster_kernelPlPvj
// OGCG: call i1 @llvm.nvvm.isspacep.shared.cluster(ptr
// OGCG: call ptr addrspace(7) @llvm.nvvm.mapa.shared.cluster(ptr addrspace(3)
// OGCG: call i32 @llvm.nvvm.getctarank.shared.cluster(ptr addrspace(3)
// OGCG-LABEL: define{{.*}}@_Z11math_kernelfdDF16_DF16bPfPdPDF16_PDF16b
// OGCG: call {{(contract )?}}float @llvm.nvvm.fabs.f32(float
// OGCG: call {{(contract )?}}float @llvm.nvvm.fabs.ftz.f32(float
// OGCG: call {{(contract )?}}float @llvm.nvvm.ex2.approx.ftz.f32(float
// OGCG: call {{(contract )?}}double @llvm.fabs.f64(double
// OGCG: call {{(contract )?}}half @llvm.nvvm.fabs.f16(half
// OGCG: call {{(contract )?}}half @llvm.nvvm.fabs.ftz.f16(half
// OGCG: call {{(contract )?}}bfloat @llvm.nvvm.fabs.bf16(bfloat
