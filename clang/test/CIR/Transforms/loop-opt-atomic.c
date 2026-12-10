// RUN: %clang_cc1 -triple aarch64-linux-android26 -O2 -fclangir -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=all %s -o - | FileCheck %s
//
// The loop pass treats a volatile or atomic load or store as an access it
// cannot see into. An atomic induction variable is no induction variable:
// its loop is neither marked parallel nor unrolled, and its atomic loads and
// stores stay. A loop that reads an atomic flag is not marked parallel.

// CHECK-LABEL: cir.func {{.*}} @ivatomic(
// CHECK: cir.load {{.*}}atomic(seq_cst)
// CHECK: cir.store {{.*}}atomic(seq_cst)
// CHECK-NOT: parallel = true
// CHECK: cir.return
void ivatomic(int *a, int n) {
  for (_Atomic int i = 0; i < n; i = i + 1)
    a[i] = 0;
}

// CHECK-LABEL: cir.func {{.*}} @ivatomic4(
// CHECK: cir.for
// CHECK: cir.store {{.*}}atomic(seq_cst)
void ivatomic4(int *a) {
  for (_Atomic int i = 0; i < 4; i = i + 1)
    a[i] = i;
}

// CHECK-LABEL: cir.func {{.*}} @ivvolatile4(
// CHECK: cir.for
// CHECK: cir.store volatile
void ivvolatile4(int *a) {
  for (volatile int i = 0; i < 4; i = i + 1)
    a[i] = i;
}

// CHECK-LABEL: cir.func {{.*}} @spin(
// CHECK: cir.load {{.*}}atomic(seq_cst)
// CHECK-NOT: parallel = true
// CHECK: cir.return
int spin(_Atomic int *flag, int *a, int n) {
  int s = 0;
  for (int i = 0; i < n; ++i)
    s += *flag + a[i];
  return s;
}
