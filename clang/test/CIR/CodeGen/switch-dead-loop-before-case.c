// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 \
// RUN:   -emit-llvm %s -o - | FileCheck %s

// Dead code with a loop before the first case of a switch that waits for a
// case nested in a statement. The loop is flattened first, so its blocks
// have predecessors among themselves; the switch erases every block that
// neither the entry block nor a case or a label reaches. Before, it left
// some and failed with "failed to legalize operation 'cir.yield'".

void g(int);

// CHECK-LABEL: define {{.*}} @dead_loop(
// CHECK: switch i32 %{{.*}}, label %[[EXIT:[^ ]+]] [
// CHECK-NEXT: i32 1, label %[[C1:[^ ]+]]
// CHECK-NEXT: i32 2, label %[[C2:[^ ]+]]
// CHECK: call void @g(i32 noundef 2)
// CHECK: br i1 %{{.*}}, label %[[EXIT]], label %[[C2]]
// CHECK: call void @g(i32 noundef 3)
// CHECK-NEXT: br label %[[EXIT]]
// CHECK: call void @g(i32 noundef 9)
// CHECK-NOT: call void @g(i32 noundef 7)
void dead_loop(int x, int y) {
  switch (x) {
    break;
    do {
      g(7);
    } while (0);
  case 1:
    g(2);
    if (y) {
    case 2:
      g(3);
    }
  }
  g(9);
}

// A loop with a back edge leaves a cycle of dead blocks.
// CHECK-LABEL: define {{.*}} @dead_cycle(
// CHECK: %[[CMP:.+]] = icmp eq i32 %{{.*}}, 1
// CHECK-NEXT: br i1 %[[CMP]], label %[[C1:[^ ]+]], label %[[DEF:[^ ]+]]
// CHECK: call void @g(i32 noundef 2)
// CHECK-NEXT: br label %[[DEF]]
// CHECK: call void @g(i32 noundef 3)
// CHECK-NEXT: call void @g(i32 noundef 9)
void dead_cycle(int x, int y, int c) {
  switch (x) {
    return;
    do {
    } while (++c < 3);
  case 1:
    g(2);
    {
    default:
      g(3);
    }
  }
  g(9);
}
