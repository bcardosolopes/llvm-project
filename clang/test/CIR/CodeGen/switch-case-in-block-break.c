// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O0 -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=CIR

// A `break` or `continue` that follows a statement holding a case label,
// before the next case label of the switch, is reachable: it leaves the
// switch or the loop, and the next case is reached only from the switch.

void f0(void);
void f1(void);
void f2(void);
void f3(void);
void f4(void);
void g(void);

// CHECK-LABEL: define {{.*}} @block_case(
// CHECK:         switch i32 %{{.+}}, label %[[EXIT1:[^ ]+]] [
// CHECK:         call void @f1()
// CHECK-NEXT:    br label %[[EXIT1]]
// CHECK:         call void @f2()
// CHECK-NEXT:    br label %[[EXIT1]]

// CIR-LABEL: cir.func {{.*}} @block_case(
// CIR:         cir.call @f1()
// CIR-NEXT:    cir.break
// CIR:         cir.case(equal, [#cir.int<2> : !s32i])
void block_case(int v) {
  switch (v) {
    {
    case 0:
      f0();
    }
    f1();
    break;
  case 2:
    f2();
  }
  g();
}

// The code after the last case leaves the switch; it does not go back to
// the first case.
// CHECK-LABEL: define {{.*}} @block_case_default(
// CHECK:         call void @f2()
// CHECK-NEXT:    br label %[[EXIT2:[^ ]+]]
// CHECK:         call void @f3()
// CHECK-NEXT:    br label %[[EXIT2]]
void block_case_default(int v) {
  switch (v) {
    {
    case 1:
      f1();
    }
    f2();
    break;
  default:
    f3();
  }
  g();
}

// CHECK-LABEL: define {{.*}} @if_case(
// CHECK:         switch i32 %{{.+}}, label %[[EXIT3:[^ ]+]] [
// CHECK:         call void @f2()
// CHECK-NEXT:    br label %[[EXIT3]]
// CHECK:         call void @f3()
// CHECK-NEXT:    br label %[[EXIT3]]
void if_case(int v, int w) {
  switch (v) {
    if (w) {
    case 1:
      f1();
    }
    f2();
    break;
  case 2:
    f3();
  }
  g();
}

// CHECK-LABEL: define {{.*}} @loop_continue(
// CHECK:         call void @f2()
// CHECK-NEXT:    br label %[[LATCH:[^ ]+]]
// CHECK:         call void @f4()
// CHECK-NEXT:    br label %[[LATCH]]
void loop_continue(int v, int n) {
  for (int i = 0; i < n; ++i) {
    switch (v) {
      {
      case 1:
        f1();
      }
      f2();
      continue;
    case 2:
      f3();
    }
    f4();
  }
}

// A switch without a case is dead code; a `continue` that stays in a switch
// nested in it does not stop its erase.
// CHECK-LABEL: define {{.*}} @dead_outer_switch(
// CHECK:         ret void
void dead_outer_switch(int x, int y) {
  for (;;) {
    switch (x) {
      switch (y) {
        {
        case 0:
          f0();
        }
        f1();
        continue;
      case 1:
        f2();
      }
    }
    break;
  }
}

// The end of the block of a label after a case leaves the switch, or goes to
// the next case after it; it does not go back to the first case.
// CHECK-LABEL: define {{.*}} @label_block_case(
// CHECK:         br i1 %{{.+}}, label %[[CASE:[^ ,]+]], label %[[EXIT:[^ ]+]]
// CHECK:         call void @f2()
// CHECK-NEXT:    br label %[[EXIT]]
// CHECK:         call void @f3()
void label_block_case(int x, int y) {
  switch (x) {
    break;
  L:
    f1();
    if (y) {
    case 3:
      f2();
    }
  }
  f3();
}
