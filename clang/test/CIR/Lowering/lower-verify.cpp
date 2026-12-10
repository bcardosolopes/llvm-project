// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -emit-llvm %s -o %t.off.ll
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -emit-llvm -mllvm -cir-lower-verify %s -o %t.on.ll
// RUN: diff %t.off.ll %t.on.ll
// RUN: FileCheck %s --input-file=%t.on.ll

// -cir-lower-verify verifies the module after each of the CIR-to-CIR passes and
// each pass of the lowering, which run with the verifier off otherwise. On
// valid input it changes nothing.

struct S { ~S(); };
int h(int);

int f(int n) {
  S s;
  int r = 0;
  for (int i = 0; i < n; ++i) {
    switch (i & 3) {
    case 0:
      r += ({ h(i); 1; });
      break;
    case 1:
      try {
        r += h(i);
      } catch (...) {
        r = -1;
      }
      continue;
    default:
      r += 2;
    }
  }
  return r;
}
// CHECK-LABEL: define {{.*}} @_Z1fi(
// CHECK:         invoke {{.*}} @_Z1hi(
