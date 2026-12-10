// RUN: echo -n "DUMMYFATBIN12345" > %t.fatbin
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu \
// RUN:   -aux-triple nvptx64-nvidia-cuda -target-sdk-version=12.8 \
// RUN:   -fcuda-include-gpubinary %t.fatbin -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -o %t.rt.cir
// RUN: FileCheck %s --check-prefix=CIR < %t.rt.cir
// RUN: cir-translate -cir-record-layout-facts-check=off --cir-to-llvmir %t.rt.cir -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM

// Verifies CUDA host attributes (#cir.cu.kernel_name, #cir.cu.shadow_name,
// #cir.cu.binary_handle) print as quoted strings and round-trip cleanly
// through cir-opt and AST-free cir-translate --cir-to-llvmir.

struct dim3 {
  unsigned x, y, z;
};
typedef struct CUstream_st *cudaStream_t;
extern "C" int __cudaPopCallConfiguration(dim3 *, dim3 *, unsigned long *,
                                          cudaStream_t *);
extern "C" int cudaLaunchKernel(const void *, dim3, dim3, void **,
                                unsigned long, cudaStream_t);

__attribute__((device)) int g_dev = 1;
__attribute__((global)) void k_rt(int *out) { *out = g_dev; }

// CIR-DAG: cir.cu.binary_handle = #cir.cu.binary_handle<"{{.*}}.fatbin">
// CIR-DAG: cu.kernel_name = #cir.cu.kernel_name<"_Z4k_rtPi">
// CIR-DAG: cu.shadow_name = #cir.cu.shadow_name<"g_dev">

// LLVM: define internal void @__cuda_register_globals(
// LLVM: call i32 @__cudaRegisterFunction(
// LLVM: call void @__cudaRegisterVar(
// LLVM: define internal void @__cuda_module_ctor()
// LLVM: call ptr @__cudaRegisterFatBinary(
