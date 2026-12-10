// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -O1 -emit-llvm-bc %t/libdev.cu -o %t/libdev.bc
//
// Linking builtin bitcode (-mlink-builtin-bitcode) must internalize linked
// definitions and propagate default function attributes, matching classic
// CodeGenAction::LinkInModules so inlined device helpers are eliminated at -O2.
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -O2 -mlink-builtin-bitcode %t/libdev.bc \
// RUN:   -fclangir -emit-llvm %t/ker.cu -o %t/cir.ll
// RUN: FileCheck --input-file=%t/cir.ll %s --check-prefix=OPT
//
// At -O0, the linked helper stays present with internal linkage and the
// propagated target-cpu attribute.
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -O0 -mlink-builtin-bitcode %t/libdev.bc \
// RUN:   -fclangir -emit-llvm %t/ker.cu -o %t/cir_o0.ll
// RUN: FileCheck --input-file=%t/cir_o0.ll %s --check-prefix=O0

// OPT-LABEL: define dso_local ptx_kernel void @_Z3kerPf(
// OPT-NOT:   define {{.*}}@__nv_helper
//
// O0: define internal {{.*}}float @__nv_helper(float {{.*}}) #[[ATTR:[0-9]+]]
// O0: attributes #[[ATTR]] = { {{.*}}"target-cpu"="sm_90"{{.*}} }

//--- libdev.cu
extern "C" __attribute__((device)) float __nv_helper(float x) {
  return x * 2.0f + 1.0f;
}

//--- ker.cu
extern "C" __attribute__((device)) float __nv_helper(float x);
__attribute__((global)) void ker(float *p) { p[0] = __nv_helper(p[0]); }
