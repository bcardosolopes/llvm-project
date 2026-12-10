// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 \
// RUN:   -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir-global-opt{rules=none static-ctors=true})' \
// RUN:   -o - | FileCheck %s
//
// A case label inside an earlier case's compound statement, as in Duff's
// device: the switch enters it past the ops before it. The evaluation does
// not fold an initializer that runs such a switch, so the constructor
// stays and computes `pick(1)`, 12, at run time. Folding only the switch's
// top-level cases gave 10.

static int pick(int k) {
  int x = 10;
  switch (k) {
  case 0: {
    x = 1;
  case 1:
    x += 2;
  }
  }
  return x;
}

// CHECK: cir.global {{.*}}@g = #cir.int<0> : !s32i
// CHECK: cir.func {{.*}}@__cxx_global_var_init()
// CHECK: cir.call @_ZL4picki(
int g = pick(1);
