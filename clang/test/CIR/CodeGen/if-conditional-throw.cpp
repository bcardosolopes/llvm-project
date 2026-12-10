// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O0 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes %s \
// RUN:   -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 \
// RUN:   -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes %s \
// RUN:   -o - | FileCheck %s

// An `if` condition that is a `?:` of a boolean value and a `throw`: the
// `throw` arm throws, and the other arm decides the `if`.

void g();

// CHECK-LABEL: define {{.*}} @_Z10throw_elsebi(
// CHECK:         icmp sgt i32 %{{.+}}, 0
// CHECK:         call void @__cxa_throw(
// CHECK:         call void @_Z1gv()
void throw_else(bool c, int x) {
  if (c ? x > 0 : throw 1)
    g();
}

// CHECK-LABEL: define {{.*}} @_Z10throw_thenbi(
// CHECK:         call void @__cxa_throw(
// CHECK:         icmp sgt i32 %{{.+}}, 0
// CHECK:         call void @_Z1gv()
void throw_then(bool c, int x) {
  if (c ? throw 1 : x > 0)
    g();
  else
    g();
}
