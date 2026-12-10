// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir -fclangir-mem2reg -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s

// A local that changes between two calls in one try block is live into the
// landing pad they share. ClangIR's mem2reg promotes it: each invoke passes
// the value that reaches it, and the landing pad starts with a phi.

void mayThrow(int);
void report(int, int);

// CHECK-LABEL: define {{.*}} @_Z1fi(
// CHECK-NOT:     alloca i32
// CHECK:         invoke void @_Z8mayThrowi(
// CHECK:         invoke void @_Z8mayThrowi(
// CHECK:         phi i32 [ 7, %{{.*}} ], [ %{{.*}}, %{{.*}} ]
// CHECK-NEXT:    landingpad { ptr, i32 }
int f(int a) {
  int x = a;
  try {
    mayThrow(x);
    x = 7;
    mayThrow(x + a);
    x = 9;
  } catch (int e) {
    report(e, x);
  }
  return x;
}
