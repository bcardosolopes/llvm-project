// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O1 -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-generic-canonicalize),cse,cir-flatten-cfg,cir-goto-solver)' --verify-each -o - | FileCheck %s
//
// A C goto whose label follows a return: CIRGen puts the label in a block
// that only the goto reaches. `canonicalize` erases that block;
// cir-generic-canonicalize keeps it, and GotoSolver then turns the goto into
// a branch to it.

int use(int);

// CHECK-LABEL: cir.func{{.*}} @f(
// CHECK-NOT:     cir.goto
// CHECK:         cir.call @use(
// CHECK:         cir.call @use(
int f(int c, int x) {
  if (c)
    goto L;
  return use(0);
L:
  return use(x);
}
