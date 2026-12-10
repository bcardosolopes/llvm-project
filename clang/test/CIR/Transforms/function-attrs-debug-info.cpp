// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++17 -O2 -fclangir \
// RUN:   -debug-info-kind=constructor -dwarf-version=5 \
// RUN:   -fclangir-debug-info-at-cirgen -emit-cir %s -o %t.g.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-function-attrs)' \
// RUN:   -o - | FileCheck %s
// RUN: cir-opt %t.g.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-function-attrs)' \
// RUN:   -o - | FileCheck %s
//
// cir-function-attrs gives fastcc to a local function only direct calls
// name. Debug information names it too (its subprogram's linkage name is its
// own name), which is no use: it gets fastcc with -g as without.

// CHECK: cir.func {{.*}}@_ZL3addii({{.*}}) -> !s32i cc(fastcc)
static int __attribute__((noinline)) add(int a, int b) { return a + b; }

int use(int x) { return add(x, 3) + add(x, 5); }
