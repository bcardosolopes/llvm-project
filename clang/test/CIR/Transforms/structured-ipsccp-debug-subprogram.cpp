// cir-structured-ipsccp gives an argument the constant every call passes
// with the CIRGen debug-information producer as without debug information:
// the linkage name in a function's `cir.debug_subprogram` names the function
// without using it.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -debug-info-kind=constructor \
// RUN:     -dwarf-version=5 -fclangir-debug-info-at-cirgen -emit-obj %s \
// RUN:     -o %t.g.o
// RUN: llvm-objcopy --dump-section=.cir=%t.g.cir %t.g.o /dev/null
// RUN: cir-opt %t.g.cir -o - \
// RUN:     --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-ipsccp)' \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -emit-obj %s -o %t.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: cir-opt %t.cir -o - \
// RUN:     --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-ipsccp)' \
// RUN:   | FileCheck %s

static int __attribute__((noinline)) scale(int x, int factor) {
  return x * factor;
}

int use(int x) { return scale(x, 3) + scale(x + 1, 3); }

// CHECK-LABEL: cir.func {{.*}}@_ZL5scaleii(
// CHECK:         %[[THREE:.+]] = cir.const #cir.int<3> : !s32i
// CHECK:         cir.binop(mul, %arg0, %[[THREE]])
