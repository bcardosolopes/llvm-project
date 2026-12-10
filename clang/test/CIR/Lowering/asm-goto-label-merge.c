// REQUIRES: x86-registered-target
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-mem2reg -O2 -disable-llvm-passes -emit-llvm %s -o - | FileCheck %s

// mem2reg promotes `v` across an asm goto whose label is also reached by
// other code. The asm goto passes `v` to the label as a target operand, and
// the lowering forwards it through a block of its own, since `callbr` passes
// no values: the label's phi takes it from that block, and the asm's inputs
// are only its own.

// CHECK-LABEL: define {{.*}} @f(i32 noundef %0, i32 noundef %1)
// CHECK:         %[[R:.*]] = callbr i32 asm "movl $1, $0; cmpl $$5, $1; jg ${2:l}", "=r,r,!i,{{.*}}"(i32 %0)
// CHECK-NEXT:      to label %[[FALL:.*]] [label %[[SPLIT:.*]]]
// CHECK:       [[SPLIT]]:
// CHECK-NEXT:    store i32 %[[R]]
// CHECK-NEXT:    br label %[[FWD:.*]]
// CHECK:       [[FWD]]:
// CHECK-NEXT:    br label %[[LAB:.*]]
// CHECK:       [[LAB]]:
// CHECK-NEXT:    phi i32 [ %1, %[[FWD]] ], [ %{{.*}}, %{{.*}} ]
int f(int x, int y) {
  int v = y;
  int r;
  if (x > 10) {
    v = y * 2;
    goto lab;
  }
  asm goto("movl %1, %0; cmpl $5, %1; jg %l[lab]" : "=r"(r) : "r"(x) : "cc" : lab);
  v += r;
  return v;
lab:
  return v + 100;
}

// The label is also the asm's fallthrough.
// CHECK-LABEL: define {{.*}} @g(i32 noundef %0)
// CHECK:         callbr void asm sideeffect "testl $$1, $0; jnz ${1:l}", "r,!i,{{.*}}"(i32 %0)
// CHECK-NEXT:      to label %[[FALL:.*]] [label %[[FWD:.*]]]
// CHECK:       [[FWD]]:
// CHECK-NEXT:    br label %[[LAB:.*]]
// CHECK:       [[LAB]]:
// CHECK-NEXT:    phi i32 [ %{{.*}}, %[[FALL]] ], [ %0, %[[FWD]] ], [ %{{.*}}, %{{.*}} ]
int g(int x) {
  int v = x;
  if (x > 10) {
    v = x * 2;
    goto lab;
  }
  asm goto("testl $1, %0; jnz %l[lab]" :: "r"(x) : "cc" : lab);
  v += 1;
lab:
  return v + 100;
}
