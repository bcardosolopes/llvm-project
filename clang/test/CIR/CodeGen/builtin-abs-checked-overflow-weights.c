// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -O0 \
// RUN:   -fsanitize=signed-integer-overflow -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -O0 \
// RUN:   -fsanitize=signed-integer-overflow -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -O0 \
// RUN:   -fsanitize=signed-integer-overflow \
// RUN:   -fsanitize-recover=signed-integer-overflow -emit-llvm %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -O0 -ftrapv \
// RUN:   -fsanitize=signed-integer-overflow -emit-llvm %s -o - | FileCheck %s

// The negate-overflow check of __builtin_abs marks its handler's branch
// unlikely, as classic clang does (EmitCheck). The weights are the array of
// integers the lowering reads, so they reach LLVM IR, both without -ftrapv
// and with it.

int a(int x) { return __builtin_abs(x); }

// CIR: cir.if %{{.*}} {
// CIR: } else {
// CIR: } {cir.branch_weights = [1048575 : i32, 1 : i32]

// CHECK-LABEL: define {{.*}} @a(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof ![[W:[0-9]+]]
// CHECK: ![[W]] = !{!"branch_weights", i32 1048575, i32 1}
