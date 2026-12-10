// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a' -o - \
// RUN:   | FileCheck %s
//
// A callee with a nested return whose body ends with a throw: the code
// after the return's region runs only when the return was not taken, in a
// `cir.if` that ends with the throw and `cir.unreachable`, as the body did,
// not with a `cir.yield` after the throw.

int use(int);

__attribute__((always_inline)) inline int f(int a) {
  if (a & 1)
    return a;
  throw a;
}

// CHECK-LABEL: cir.func {{.*}} @_Z3runi(
// CHECK-NOT: cir.call {{.*}}@_Z1fi
// CHECK: cir.if
// CHECK: cir.throw
// CHECK-NEXT: cir.unreachable
// CHECK-NEXT: }
int run(int x) {
  try {
    return use(f(x));
  } catch (int e) {
    return e;
  }
}
