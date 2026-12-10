// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fopenmp -fclangir -emit-llvm %s -o - | FileCheck %s

// A static declared in a switch body and used in a later case builds its
// address again there, unless OpenMP has replaced the address with a private
// copy's: the region must use the copy, not the shared static.

int g(int);

int private_static_after_case(int x) {
  int r = 0;
  switch (x) {
    static int s = 100;
  case 0:
#pragma omp parallel private(s) reduction(+ : r)
    {
      s = g(0);
      r += s;
    }
    return r + s;
  }
  return -1;
}
// CHECK-LABEL: define internal void @private_static_after_case..omp_par(
// CHECK-NOT:     store {{.*}} @private_static_after_case.s
// CHECK:         ret void
