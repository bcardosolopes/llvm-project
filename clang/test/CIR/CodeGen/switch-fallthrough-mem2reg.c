// A case that falls through is a successor of the flattened switch and of the
// case before it. ClangIR's mem2reg promotes a local that both write.
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir -fclangir-mem2reg -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s

// CHECK-LABEL: define {{.*}} @f(
// CHECK-NOT:     alloca
// CHECK:         switch i32
// CHECK:         phi i32
// CHECK-NOT:     alloca
// CHECK:         ret i32
int f(int c, int a) {
  int x = a;
  switch (c) {
  case 1: x = 3; __attribute__((fallthrough));
  case 2: x += 5; __attribute__((fallthrough));
  case 3: x *= 7; break;
  }
  return x;
}
