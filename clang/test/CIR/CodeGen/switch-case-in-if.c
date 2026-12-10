// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 \
// RUN:   -emit-llvm %s -o - | FileCheck %s

// A case in an `if` of the switch body: the switch is flattened after the
// `if`, as after a scope or a loop that holds a case. Before, its `break`
// was not lowered ("failed to legalize operation 'cir.break'").

void g(int);

// CHECK-LABEL: define {{.*}} @if_case(
// CHECK: switch i32 %{{.*}}, label %[[EXIT:[^ ]+]] [
// CHECK-NEXT: i32 1, label %[[C1:[^ ]+]]
// CHECK-NEXT: i32 2, label %[[TAIL:[^ ]+]]
// CHECK: call void @g(i32 noundef 1)
// CHECK-NEXT: br label %[[TAIL]]
// CHECK: phi i32 [ 2, %[[C1]] ], [ 3, %{{[^ ]+}} ]
// CHECK-NEXT: call void @g(i32 noundef %{{.*}})
// CHECK-NEXT: br label %[[EXIT]]
void if_case(int v, int y) {
  switch (v) {
    if (y) {
    case 1:
      g(1);
    }
    g(2);
    break;
  case 2:
    g(3);
  }
}

// CHECK-LABEL: define {{.*}} @if_else_case(
// CHECK: switch i32 %{{.*}}, label %[[EXIT:[^ ]+]] [
// CHECK-NEXT: i32 1, label %[[TAIL:[^ ]+]]
// CHECK-NEXT: i32 2, label %[[C2:[^ ]+]]
// CHECK: call void @g(i32 noundef 11)
// CHECK-NEXT: br label %[[TAIL]]
// CHECK: phi i32 [ 12, %[[C2]] ], [ 10, %{{[^ ]+}} ]
// CHECK-NEXT: call void @g(i32 noundef %{{.*}})
// CHECK-NEXT: br label %[[EXIT]]
void if_else_case(int v, int y) {
  switch (v) {
    if (y) {
    case 1:
      g(10);
      break;
    } else {
    case 2:
      g(11);
    }
    g(12);
  }
}
