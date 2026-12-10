// RUN: echo -n "FATBIN_AAA_12345" > %t.a.fatbin
// RUN: echo -n "FATBIN_BBB_67890" > %t.b.fatbin
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu \
// RUN:   -aux-triple nvptx64-nvidia-cuda -target-sdk-version=12.8 \
// RUN:   -fcuda-include-gpubinary %t.a.fatbin -DTU1 -fclangir -emit-cir %s \
// RUN:   -o %t.tu1.cir
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu \
// RUN:   -aux-triple nvptx64-nvidia-cuda -target-sdk-version=12.8 \
// RUN:   -fcuda-include-gpubinary %t.b.fatbin -DTU2 -fclangir -emit-cir %s \
// RUN:   -o %t.tu2.cir
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -x c++ -DCPP_TU \
// RUN:   -fclangir -emit-cir %s -o %t.cpp.cir
// RUN: cir-link -cir-record-layout-facts-check=off %t.tu1.cir %t.tu2.cir %t.cpp.cir -o %t.linked.cir
// RUN: cir-translate -cir-record-layout-facts-check=off --cir-to-llvmir %t.linked.cir -o - \
// RUN:   | FileCheck %s --check-prefix=LINKED
//
// Reverse order (plain C++ first, then two -fgpu-rdc CUDA host TUs with
// distinct source file names so each gets its own __nv_<guid> module ID):
// RUN: cp %s %t.tu1.cu
// RUN: cp %s %t.tu2.cu
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu \
// RUN:   -aux-triple nvptx64-nvidia-cuda -target-sdk-version=12.8 -fgpu-rdc \
// RUN:   -fcuda-include-gpubinary %t.a.fatbin -DTU1 -fclangir -emit-cir \
// RUN:   %t.tu1.cu -o %t.rdc1.cir
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu \
// RUN:   -aux-triple nvptx64-nvidia-cuda -target-sdk-version=12.8 -fgpu-rdc \
// RUN:   -fcuda-include-gpubinary %t.b.fatbin -DTU2 -fclangir -emit-cir \
// RUN:   %t.tu2.cu -o %t.rdc2.cir
// RUN: cir-link -cir-record-layout-facts-check=off %t.cpp.cir %t.rdc1.cir %t.rdc2.cir -o %t.rdc.cir
// RUN: cir-translate -cir-record-layout-facts-check=off --cir-to-llvmir %t.rdc.cir -o - \
// RUN:   | FileCheck %s --check-prefix=RDC
//
// Pre-Prepare modules with differing cir.cu.binary_handle must still fail:
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu \
// RUN:   -aux-triple nvptx64-nvidia-cuda -target-sdk-version=12.8 \
// RUN:   -fcuda-include-gpubinary %t.a.fatbin -DTU1 -fclangir \
// RUN:   -clangir-disable-passes -emit-cir %s -o %t.raw1.cir
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu \
// RUN:   -aux-triple nvptx64-nvidia-cuda -target-sdk-version=12.8 \
// RUN:   -fcuda-include-gpubinary %t.b.fatbin -DTU2 -fclangir \
// RUN:   -clangir-disable-passes -emit-cir %s -o %t.raw2.cir
// RUN: not cir-link -cir-record-layout-facts-check=off %t.raw1.cir %t.raw2.cir -o %t.bad.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=RAWERR

#ifdef CPP_TU
int pure_cpp(int x) { return x + 1; }
#else
struct dim3 {
  unsigned x, y, z;
};
typedef struct CUstream_st *cudaStream_t;
extern "C" int __cudaPopCallConfiguration(dim3 *, dim3 *, unsigned long *,
                                          cudaStream_t *);
extern "C" int cudaLaunchKernel(const void *, dim3, dim3, void **,
                                unsigned long, cudaStream_t);
#ifdef TU1
__attribute__((device)) int g_dev1 = 1;
__attribute__((global)) void k1(int *out) { *out = g_dev1; }
#endif
#ifdef TU2
__attribute__((device)) int g_dev2 = 2;
__attribute__((global)) void k2(int *out) { *out = g_dev2; }
#endif
#endif

// LINKED-DAG: @__cuda_fatbin_str = private constant [16 x i8] c"FATBIN_AAA_12345", section ".nv_fatbin", align 8
// LINKED-DAG: @__cuda_fatbin_str.cirlink.1 = private constant [16 x i8] c"FATBIN_BBB_67890", section ".nv_fatbin", align 8
// LINKED-DAG: @llvm.global_ctors = appending global [2 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @__cuda_module_ctor, ptr null }, { i32, ptr, ptr } { i32 65535, ptr @__cuda_module_ctor.cirlink.1, ptr null }]
// LINKED: call i32 @__cudaRegisterFunction(ptr %0, ptr @_Z17__device_stub__k1Pi
// LINKED: call void @__cudaRegisterVar(ptr %0, ptr @g_dev1
// LINKED: define internal void @__cuda_module_ctor()
// LINKED: call ptr @__cudaRegisterFatBinary(ptr @__cuda_fatbin_wrapper)
// LINKED: call i32 @atexit(ptr @__cuda_module_dtor)
// LINKED: call i32 @__cudaRegisterFunction(ptr %0, ptr @_Z17__device_stub__k2Pi
// LINKED: call void @__cudaRegisterVar(ptr %0, ptr @g_dev2
// LINKED: define internal void @__cuda_module_ctor.cirlink.1()
// LINKED: call ptr @__cudaRegisterFatBinary(ptr @__cuda_fatbin_wrapper.cirlink.1)
// LINKED: call i32 @atexit(ptr @__cuda_module_dtor.cirlink.1)
// LINKED: define dso_local noundef i32 @_Z8pure_cppi(

// RDC-DAG: @__cuda_fatbin_str = private constant [16 x i8] c"FATBIN_AAA_12345", section "__nv_relfatbin", align 8
// RDC-DAG: @__cuda_fatbin_str.cirlink.1 = private constant [16 x i8] c"FATBIN_BBB_67890", section "__nv_relfatbin", align 8
// RDC-DAG: @__fatbinwrap__nv_{{[0-9a-f]+}} = alias { i32, i32, ptr, ptr }, ptr @__cuda_fatbin_wrapper
// RDC-DAG: @__fatbinwrap__nv_{{[0-9a-f]+}} = alias { i32, i32, ptr, ptr }, ptr @__cuda_fatbin_wrapper.cirlink.1
// RDC: define internal void @__cuda_module_ctor()
// RDC: call void @__cudaRegisterLinkedBinary__nv_{{[0-9a-f]+}}(ptr @__cuda_register_globals, ptr @__cuda_fatbin_wrapper, ptr @__cuda_module_id, ptr @__cuda_dummy_cb)
// RDC: define internal void @__cuda_module_ctor.cirlink.1()
// RDC: call void @__cudaRegisterLinkedBinary__nv_{{[0-9a-f]+}}(ptr @__cuda_register_globals.cirlink.1, ptr @__cuda_fatbin_wrapper.cirlink.1, ptr @__cuda_module_id.cirlink.1, ptr @__cuda_dummy_cb.cirlink.1)

// RAWERR: error: module attribute 'cir.cu.binary_handle' is {{.*}} and there is no rule for merging it
