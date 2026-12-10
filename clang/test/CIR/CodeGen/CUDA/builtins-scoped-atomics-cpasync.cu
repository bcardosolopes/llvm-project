// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_80 -target-feature +ptx70 -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_80 -target-feature +ptx70 -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=OGCG

// Verifies NVPTX generic `atomicInc`/`atomicDec` (`uinc_wrap`/`udec_wrap`),
// CTA/system-scoped atomics (`__nvvm_atom_{cta,sys}_*`), and Ampere/Hopper
// `cp.async` shared-from-global copies (2-arg and 3-arg `_s` forms) match
// classic CodeGen.

__attribute__((global)) void atom_inc_dec_kernel(unsigned *up, unsigned v,
                                                 unsigned *out) {
  out[0] = __nvvm_atom_inc_gen_ui(up, v);
  out[1] = __nvvm_atom_dec_gen_ui(up, v);
}

__attribute__((global)) void scoped_atomics_kernel(int *ip, unsigned *up,
                                                   long long *llp, float *fp,
                                                   double *dp,
                                                   unsigned short *usp,
                                                   long long *out) {
  int k = 0;
  out[k++] = __nvvm_atom_cta_add_gen_i(ip, 1);
  out[k++] = __nvvm_atom_sys_add_gen_ll(llp, 2LL);
  out[k++] = (long long)__nvvm_atom_cta_add_gen_f(fp, 1.0f);
  out[k++] = (long long)__nvvm_atom_sys_add_gen_d(dp, 2.0);
  out[k++] = __nvvm_atom_cta_xchg_gen_i(ip, 3);
  out[k++] = __nvvm_atom_sys_xchg_gen_ll(llp, 4LL);
  out[k++] = __nvvm_atom_cta_max_gen_i(ip, 5);
  out[k++] = __nvvm_atom_sys_max_gen_ui(up, 6u);
  out[k++] = __nvvm_atom_cta_min_gen_i(ip, 7);
  out[k++] = __nvvm_atom_sys_min_gen_ull((unsigned long long *)llp, 8ULL);
  out[k++] = __nvvm_atom_cta_inc_gen_ui(up, 9u);
  out[k++] = __nvvm_atom_cta_dec_gen_ui(up, 10u);
  out[k++] = __nvvm_atom_sys_inc_gen_ui(up, 11u);
  out[k++] = __nvvm_atom_sys_dec_gen_ui(up, 12u);
  out[k++] = __nvvm_atom_cta_and_gen_i(ip, 13);
  out[k++] = __nvvm_atom_sys_and_gen_ll(llp, 14LL);
  out[k++] = __nvvm_atom_cta_or_gen_i(ip, 15);
  out[k++] = __nvvm_atom_sys_or_gen_ll(llp, 16LL);
  out[k++] = __nvvm_atom_cta_xor_gen_i(ip, 17);
  out[k++] = __nvvm_atom_sys_xor_gen_ll(llp, 18LL);
  out[k++] = __nvvm_atom_cta_cas_gen_us(usp, 1, 2);
  out[k++] = __nvvm_atom_cta_cas_gen_i(ip, 3, 4);
  out[k++] = __nvvm_atom_sys_cas_gen_ll(llp, 5LL, 6LL);
}

__attribute__((global)) void
cp_async_kernel(__attribute__((address_space(3))) void *dst,
                __attribute__((address_space(1))) const void *src, int sz) {
  __nvvm_cp_async_ca_shared_global_4(dst, src);
  __nvvm_cp_async_ca_shared_global_4(dst, src, sz);
  __nvvm_cp_async_ca_shared_global_8(dst, src);
  __nvvm_cp_async_ca_shared_global_8(dst, src, sz);
  __nvvm_cp_async_ca_shared_global_16(dst, src);
  __nvvm_cp_async_ca_shared_global_16(dst, src, sz);
  __nvvm_cp_async_cg_shared_global_16(dst, src);
  __nvvm_cp_async_cg_shared_global_16(dst, src, sz);
}

// CHECK-LABEL: define{{.*}}@_Z19atom_inc_dec_kernelPj
// CHECK: atomicrmw uinc_wrap ptr {{.*}}, i32 {{.*}} seq_cst
// CHECK: atomicrmw udec_wrap ptr {{.*}}, i32 {{.*}} seq_cst

// CHECK-LABEL: define{{.*}}@_Z21scoped_atomics_kernelPiPjPxPfPdPtS1_
// CHECK: call i32 @llvm.nvvm.atomic.add.gen.i.cta.i32.p0(ptr {{.*}}, i32
// CHECK: call i64 @llvm.nvvm.atomic.add.gen.i.sys.i64.p0(ptr {{.*}}, i64
// CHECK: call float @llvm.nvvm.atomic.add.gen.f.cta.f32.p0(ptr {{.*}}, float
// CHECK: call double @llvm.nvvm.atomic.add.gen.f.sys.f64.p0(ptr {{.*}}, double
// CHECK: call i32 @llvm.nvvm.atomic.exch.gen.i.cta.i32.p0(ptr {{.*}}, i32
// CHECK: call i64 @llvm.nvvm.atomic.exch.gen.i.sys.i64.p0(ptr {{.*}}, i64
// CHECK: call i32 @llvm.nvvm.atomic.max.gen.i.cta.i32.p0(ptr {{.*}}, i32
// CHECK: call i32 @llvm.nvvm.atomic.max.gen.i.sys.i32.p0(ptr {{.*}}, i32
// CHECK: call i32 @llvm.nvvm.atomic.min.gen.i.cta.i32.p0(ptr {{.*}}, i32
// CHECK: call i64 @llvm.nvvm.atomic.min.gen.i.sys.i64.p0(ptr {{.*}}, i64
// CHECK: call i32 @llvm.nvvm.atomic.inc.gen.i.cta.i32.p0(ptr {{.*}}, i32
// CHECK: call i32 @llvm.nvvm.atomic.dec.gen.i.cta.i32.p0(ptr {{.*}}, i32
// CHECK: call i32 @llvm.nvvm.atomic.inc.gen.i.sys.i32.p0(ptr {{.*}}, i32
// CHECK: call i32 @llvm.nvvm.atomic.dec.gen.i.sys.i32.p0(ptr {{.*}}, i32
// CHECK: call i32 @llvm.nvvm.atomic.and.gen.i.cta.i32.p0(ptr {{.*}}, i32
// CHECK: call i64 @llvm.nvvm.atomic.and.gen.i.sys.i64.p0(ptr {{.*}}, i64
// CHECK: call i32 @llvm.nvvm.atomic.or.gen.i.cta.i32.p0(ptr {{.*}}, i32
// CHECK: call i64 @llvm.nvvm.atomic.or.gen.i.sys.i64.p0(ptr {{.*}}, i64
// CHECK: call i32 @llvm.nvvm.atomic.xor.gen.i.cta.i32.p0(ptr {{.*}}, i32
// CHECK: call i64 @llvm.nvvm.atomic.xor.gen.i.sys.i64.p0(ptr {{.*}}, i64
// CHECK: call i16 @llvm.nvvm.atomic.cas.gen.i.cta.i16.p0(ptr {{.*}}, i16
// CHECK: call i32 @llvm.nvvm.atomic.cas.gen.i.cta.i32.p0(ptr {{.*}}, i32
// CHECK: call i64 @llvm.nvvm.atomic.cas.gen.i.sys.i64.p0(ptr {{.*}}, i64

// CHECK-LABEL: define{{.*}}@_Z15cp_async_kernelPU3AS3vPU3AS1Kvi
// CHECK: call void @llvm.nvvm.cp.async.ca.shared.global.4(ptr addrspace(3) {{.*}}, ptr addrspace(1)
// CHECK: call void @llvm.nvvm.cp.async.ca.shared.global.4.s(ptr addrspace(3) {{.*}}, ptr addrspace(1) {{.*}}, i32
// CHECK: call void @llvm.nvvm.cp.async.ca.shared.global.8(ptr addrspace(3) {{.*}}, ptr addrspace(1)
// CHECK: call void @llvm.nvvm.cp.async.ca.shared.global.8.s(ptr addrspace(3) {{.*}}, ptr addrspace(1) {{.*}}, i32
// CHECK: call void @llvm.nvvm.cp.async.ca.shared.global.16(ptr addrspace(3) {{.*}}, ptr addrspace(1)
// CHECK: call void @llvm.nvvm.cp.async.ca.shared.global.16.s(ptr addrspace(3) {{.*}}, ptr addrspace(1) {{.*}}, i32
// CHECK: call void @llvm.nvvm.cp.async.cg.shared.global.16(ptr addrspace(3) {{.*}}, ptr addrspace(1)
// CHECK: call void @llvm.nvvm.cp.async.cg.shared.global.16.s(ptr addrspace(3) {{.*}}, ptr addrspace(1) {{.*}}, i32

// OGCG-LABEL: define{{.*}}@_Z19atom_inc_dec_kernelPj
// OGCG: atomicrmw uinc_wrap ptr {{.*}}, i32 {{.*}} seq_cst
// OGCG: atomicrmw udec_wrap ptr {{.*}}, i32 {{.*}} seq_cst
// OGCG-LABEL: define{{.*}}@_Z21scoped_atomics_kernelPiPjPxPfPdPtS1_
// OGCG: call i32 @llvm.nvvm.atomic.add.gen.i.cta.i32.p0(
// OGCG: call {{(contract )?}}double @llvm.nvvm.atomic.add.gen.f.sys.f64.p0(
// OGCG: call i64 @llvm.nvvm.atomic.cas.gen.i.sys.i64.p0(
// OGCG-LABEL: define{{.*}}@_Z15cp_async_kernelPU3AS3vPU3AS1Kvi
// OGCG: call void @llvm.nvvm.cp.async.ca.shared.global.4(
// OGCG: call void @llvm.nvvm.cp.async.cg.shared.global.16.s(
