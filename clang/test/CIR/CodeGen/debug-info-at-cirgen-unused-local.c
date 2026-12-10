// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -O0 \
// RUN:   -fclangir-debug-info-at-cirgen \
// RUN:   -debug-info-kind=limited -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O0 \
// RUN:   -debug-info-kind=limited -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -O0 \
// RUN:   -fclangir-debug-info-at-cirgen \
// RUN:   -fclangir-mem2reg -debug-info-kind=limited -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=VLA

// A local that nothing reads or writes keeps its slot at -O0, and its
// variable is declared on it, as in classic CodeGen, when CIRGen describes
// the debug information. With CIR mem2reg, a slot that nothing uses gets no
// declaration, which mem2reg would take for a use it can remove: the slot
// stays as without -g (here a VLA at -O0).

struct A { int x; };

void unused(void) {
  struct A a;
}

// CHECK-LABEL: define {{.*}} @unused(
// CHECK: #dbg_declare(ptr %{{.*}}, ![[A:[0-9]+]], !DIExpression(),
// CHECK: ![[A]] = !DILocalVariable(name: "a",

int vla(int n) {
  int arr[n];
  return n;
}

// VLA-LABEL: define {{.*}} @vla(
// VLA: alloca i32, i64 %{{[0-9]+}}
// VLA-NOT: #dbg_declare(ptr poison
// VLA: ret i32
