// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device -target-cpu sm_80 \
// RUN:   -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=CIR-NOFTZ
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device -target-cpu sm_80 \
// RUN:   -fdenormal-fp-math-f32=preserve-sign,preserve-sign -fclangir -emit-cir \
// RUN:   %s -o - | FileCheck %s --check-prefix=CIR-FTZ
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device -target-cpu sm_80 \
// RUN:   -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM-NOFTZ
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device -target-cpu sm_80 \
// RUN:   -fdenormal-fp-math-f32=preserve-sign,preserve-sign -fclangir -emit-llvm \
// RUN:   %s -o - | FileCheck %s --check-prefix=LLVM-FTZ
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device -target-cpu sm_80 \
// RUN:   -fdenormal-fp-math-f32=preserve-sign,preserve-sign -emit-llvm \
// RUN:   %s -o - | FileCheck %s --check-prefix=OGCG-FTZ

// Verifies that NVPTX CUDA device compilation emits the `nvvm-reflect-ftz`
// module flag (`Override`, `0` or `1` from `FP32DenormalMode.Output`), matching
// classic CodeGen so LLVM's `NVVMReflect` pass folds `__nvvm_reflect("__CUDA_FTZ")`
// in linked `libdevice` math functions.

__attribute__((global)) void k(float *p) { *p = 1.0f; }

// CIR-NOFTZ: cir.nvvm_reflect_ftz = 0 : i32
// CIR-FTZ: cir.nvvm_reflect_ftz = 1 : i32
// LLVM-NOFTZ: !{i32 4, !"nvvm-reflect-ftz", i32 0}
// LLVM-FTZ: !{i32 4, !"nvvm-reflect-ftz", i32 1}
// OGCG-FTZ: !{i32 4, !"nvvm-reflect-ftz", i32 1}
