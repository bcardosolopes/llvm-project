// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90a -fgpu-rdc -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=DEV
// RUN: echo -n "DUMMYFATBIN12345" > %t.fatbin
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu \
// RUN:   -aux-triple nvptx64-nvidia-cuda -target-sdk-version=12.8 -fgpu-rdc \
// RUN:   -fcuda-include-gpubinary %t.fatbin -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=HOST
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu \
// RUN:   -aux-triple nvptx64-nvidia-cuda -target-sdk-version=12.8 -fgpu-rdc \
// RUN:   -fcuda-include-gpubinary %t.fatbin -DEMPTY_TU -fclangir -emit-llvm %s \
// RUN:   -o - | FileCheck %s --check-prefix=EMPTY

// Verifies CUDA relocatable device code (-fgpu-rdc) in ClangIR:
// 1. Device-side compilation preserves external __device__/__constant__ globals
//    and handles getMangledName without errorNYI.
// 2. Host-side compilation leaves __device__/__constant__ shadows external,
//    places the fatbin in section "__nv_relfatbin", emits "__nv_module_id",
//    creates the external "__fatbinwrap__nv_<guid>" alias, and calls
//    "__cudaRegisterLinkedBinary__nv_<guid>" from __cuda_module_ctor.
// 3. An empty TU (no kernels or device vars) still registers its linked binary
//    with a dummy registration callback under -fgpu-rdc.

#ifndef EMPTY_TU
struct dim3 {
  unsigned x, y, z;
};
typedef struct CUstream_st *cudaStream_t;
extern "C" int __cudaPopCallConfiguration(dim3 *, dim3 *, unsigned long *,
                                          cudaStream_t *);
extern "C" int cudaLaunchKernel(const void *, dim3, dim3, void **,
                                unsigned long, cudaStream_t);

__attribute__((device)) int g_dev_var = 42;
static __attribute__((device)) int s_dev_var = 99;
__attribute__((constant)) int g_const_var = 7;

__attribute__((global)) void k_rdc(int *out) {
  *out = g_dev_var + s_dev_var + g_const_var;
}
#endif

int host_fn() { return 1; }

// DEV-DAG: @g_dev_var = addrspace(1) externally_initialized global i32 42, align 4
// DEV-DAG: @g_const_var = addrspace(4) externally_initialized constant i32 7, align 4
// DEV-DAG: @_ZL9s_dev_var = internal addrspace(1) global i32 99, align 4
// DEV: define dso_local ptx_kernel void @_Z5k_rdcPi(

// HOST-DAG: @__cuda_fatbin_str = private constant [16 x i8] c"DUMMYFATBIN12345", section "__nv_relfatbin", align 8
// HOST-DAG: @__cuda_fatbin_wrapper = internal constant { i32, i32, ptr, ptr } { i32 1180844977, i32 1, ptr @__cuda_fatbin_str, ptr null }, section ".nvFatBinSegment", align 8
// HOST-DAG: @__cuda_module_id = private constant [{{[0-9]+}} x i8] c"__nv_[[MODID:[0-9a-f]+]]\00", section "__nv_module_id", align 32
// HOST-DAG: @g_dev_var = global i32 undef, align 4
// HOST-DAG: @g_const_var = global i32 undef, align 4
// HOST-DAG: @__fatbinwrap__nv_[[MODID]] = alias { i32, i32, ptr, ptr }, ptr @__cuda_fatbin_wrapper
// HOST-NOT: @__cuda_gpubin_handle
// HOST: define internal void @__cuda_register_globals(ptr
// HOST: define internal void @__cuda_module_ctor()
// HOST: call void @__cudaRegisterLinkedBinary__nv_[[MODID]](ptr @__cuda_register_globals, ptr @__cuda_fatbin_wrapper, ptr @__cuda_module_id, ptr @__cuda_dummy_cb)
// HOST-NOT: __cudaRegisterFatBinary(
// HOST-NOT: __cuda_module_dtor

// EMPTY-DAG: @__cuda_fatbin_str = private constant [16 x i8] c"DUMMYFATBIN12345", section "__nv_relfatbin", align 8
// EMPTY-DAG: @__cuda_module_id = private constant [{{[0-9]+}} x i8] c"__nv_[[EMODID:[0-9a-f]+]]\00", section "__nv_module_id", align 32
// EMPTY-DAG: @__fatbinwrap__nv_[[EMODID]] = alias { i32, i32, ptr, ptr }, ptr @__cuda_fatbin_wrapper
// EMPTY: define internal void @__cuda_dummy_reg(ptr
// EMPTY: define internal void @__cuda_module_ctor()
// EMPTY: call void @__cudaRegisterLinkedBinary__nv_[[EMODID]](ptr @__cuda_dummy_reg, ptr @__cuda_fatbin_wrapper, ptr @__cuda_module_id, ptr @__cuda_dummy_cb)
