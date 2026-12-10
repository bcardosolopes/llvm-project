// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O1 -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-generic-canonicalize))' --verify-each -o - | FileCheck %s
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-generic-canonicalize),cse,cir-flatten-cfg,cir-goto-solver)' --verify-each -o /dev/null
//
// A computed goto: the labels are reached through block addresses, not
// through `cir.goto`, and their blocks have no predecessor. They stay.

int use(int);

// CHECK-LABEL: cir.func{{.*}} @f(
// CHECK-DAG:     cir.label "a"
// CHECK-DAG:     cir.label "b"
int f(int i) {
  static void *table[] = {&&a, &&b};
  goto *table[i & 1];
a:
  return use(1);
b:
  return use(2);
}
