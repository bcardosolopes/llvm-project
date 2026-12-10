// RUN: %clang_cc1 -std=c++20 -triple aarch64-none-linux-android29 -O1 -fclangir -fclangir-mem2reg -emit-llvm -Wno-uninitialized %s -o - | FileCheck %s
//
// mem2reg turns the uninitialized part into `#cir.undef`. The complex value
// then has a constant part and an undef part, which no `#cir.const_complex`
// can hold; this used to assert in the fold of `cir.complex.create`.

void sink(int _Complex);

// CHECK-LABEL: define {{.*}} @_Z9oneUninitv(
// CHECK:         call void @_Z4sinkCi(
void oneUninit() {
  int a;
  int _Complex c = {1, a};
  sink(c);
}
