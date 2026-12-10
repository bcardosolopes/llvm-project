// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -O0 -ftrapv \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=TRAPV
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -O0 \
// RUN:   -fsanitize=signed-integer-overflow \
// RUN:   -fsanitize-trap=signed-integer-overflow -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=TRAP
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -O0 -ftrapv \
// RUN:   -fsanitize=signed-integer-overflow \
// RUN:   -fsanitize-trap=signed-integer-overflow -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=TRAP

// Overflow trap checks mark the trap's branch unlikely, as classic clang's
// EmitTrapCheck does: under -ftrapv, which branches on the overflow, and for
// abs in trap mode, which branches on its absence.

int add(int a, int b) { return a + b; }
int babs(int a) { return __builtin_abs(a); }

// TRAPV-LABEL: define {{.*}} @add(
// TRAPV: br i1 %{{.*}}, label %[[T1:[0-9]+]], label %{{.*}}, !prof ![[U:[0-9]+]]
// TRAPV: [[T1]]:
// TRAPV-NEXT: call void @llvm.ubsantrap(i8 0)
// TRAPV-LABEL: define {{.*}} @babs(
// TRAPV: br i1 %{{.*}}, label %[[T2:[0-9]+]], label %{{.*}}, !prof ![[U]]
// TRAPV: [[T2]]:
// TRAPV-NEXT: call void @llvm.ubsantrap(i8 21)
// TRAPV: ![[U]] = !{!"branch_weights", i32 1, i32 1048575}

// TRAP-LABEL: define {{.*}} @babs(
// TRAP: br i1 %{{.*}}, label %{{.*}}, label %[[T:[0-9]+]], !prof ![[L:[0-9]+]]
// TRAP: [[T]]:
// TRAP-NEXT: call void @llvm.ubsantrap(i8 13)
// TRAP: ![[L]] = !{!"branch_weights", i32 1048575, i32 1}
