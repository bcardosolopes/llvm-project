// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O0 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O0 \
// RUN:   -fcxx-exceptions -fexceptions -emit-llvm %s -o - | FileCheck %s

// Dead code before the first case of a switch, whose flattened blocks use
// the values of earlier dead blocks: the ternary leaves one block that
// defines the result of `h()` and a later one that uses it. The switch
// erases all of them. With constant arms the ternary is a select.

int h();
void g(int);

// CHECK-LABEL: define {{.*}} @_Z10dead_valueii(
// CHECK-NOT: call {{.*}} @_Z1hv
// CHECK: ret i32
int dead_value(int x, int y) {
  switch (x) {
    g(h() + (y ? h() : 2));
  case 1:
    return 1;
  }
  return 0;
}

// CHECK-LABEL: define {{.*}} @_Z11dead_selectii(
// CHECK-NOT: call {{.*}} @_Z1hv
// CHECK: ret i32
int dead_select(int x, int y) {
  switch (x) {
    g(h() + (y ? 1 : 2));
  case 1:
    return 1;
  }
  return 0;
}

// The same in a dead loop whose `continue` leaves a scope with a
// destructor.
struct D {
  ~D();
};

// CHECK-LABEL: define {{.*}} @_Z18dead_loop_continueii(
// CHECK-NOT: call {{.*}} @_Z1hv
// CHECK-NOT: call {{.*}} @_ZN1DD1Ev
// CHECK: ret i32
int dead_loop_continue(int x, int y) {
  switch (x) {
    while (y) {
      D d;
      if (h())
        continue;
      g(h() + (y ? 1 : 2));
    }
  case 1:
    return 1;
  }
  return 0;
}
