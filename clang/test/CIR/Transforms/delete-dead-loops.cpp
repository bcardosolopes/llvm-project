// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-delete-dead-loops -o - | FileCheck %s
//
// A `mustprogress` loop whose only effect is on a local that nothing reads
// after it goes. ClangIR's structured loops carry no values, so `p` stays in
// memory; the loop is dead because no read of `p` follows it.

void sink(int *);

// CHECK-LABEL: cir.func {{.*}} @_Z4deadPiS_(
// CHECK-NOT: cir.while
// CHECK: cir.return
int *dead(int *b, int *e) {
  int *p = e;
  while (p != b)
    --p;
  return b;
}

// `p` is read after the loop: the loop stays.
// CHECK-LABEL: cir.func {{.*}} @_Z9readAfterPiS_(
// CHECK: cir.while
int *readAfter(int *b, int *e) {
  int *p = e;
  while (p != b)
    --p;
  return p;
}

// A call in the loop may have an effect: the loop stays.
// CHECK-LABEL: cir.func {{.*}} @_Z8withCallPiS_(
// CHECK: cir.while
int *withCall(int *b, int *e) {
  int *p = e;
  while (p != b)
    sink(--p);
  return b;
}

// A volatile store keeps the loop.
// CHECK-LABEL: cir.func {{.*}} @_Z13volatileStorePiS_(
// CHECK: cir.while
int *volatileStore(int *b, int *e) {
  int *volatile p = e;
  while (p != b)
    p = p - 1;
  return b;
}

// The read before the inner loop runs again after it in the next iteration
// of the outer loop: the inner loop stays.
// CHECK-LABEL: cir.func {{.*}} @_Z15readInOuterLoopPiS_i(
// CHECK: cir.for
// CHECK: cir.while
int *readInOuterLoop(int *b, int *e, int n) {
  int *p = e;
  for (int i = 0; i < n; ++i) {
    sink(p);
    while (p != b)
      --p;
  }
  return b;
}

// A read of `p` that runs only before the loop does not keep it.
// CHECK-LABEL: cir.func {{.*}} @_Z10readBeforePiS_(
// CHECK-NOT: cir.while
// CHECK: cir.return
int *readBefore(int *b, int *e) {
  int *p = e;
  sink(p);
  while (p != b)
    --p;
  return b;
}

// Without the `mustprogress` hint an empty loop may be meant to run forever.
// CHECK-LABEL: cir.func {{.*}} @_Z4spinPiS_(
// CHECK: cir.for
void spin(int *b, int *e) {
  for (;;) {
  }
}

// An inner loop without the hint may run forever: neither it nor the loop
// around it goes.
// CHECK-LABEL: cir.func {{.*}} @_Z9innerSpini(
// CHECK: cir.while
// CHECK: cir.while
void innerSpin(int k) {
  int i = 0;
  while (i < k) {
    while (1) {
    }
    ++i;
  }
}
