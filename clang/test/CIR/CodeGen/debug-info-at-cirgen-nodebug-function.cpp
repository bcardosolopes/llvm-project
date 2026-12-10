// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -debug-info-kind=constructor -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -debug-info-kind=constructor -O2 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 \
// RUN:   -debug-info-kind=constructor -emit-llvm %s -o - | FileCheck %s

// When CIRGen describes the debug information, a function with the nodebug
// attribute gets none, as in classic CodeGen: no subprogram, no debug
// records for its parameters and locals, and no locations. A function
// beside it keeps its own.

__attribute__((nodebug)) int hidden(int a, int *p) {
  int sum = a;
  for (int i = 0; i < 4; ++i)
    sum += p[i];
  return sum;
}

int shown(int b) {
  int twice = b * 2;
  return twice;
}

// CHECK-LABEL: define {{.*}} @_Z6hiddeniPi(
// CHECK-NOT:     !dbg
// CHECK-NOT:     #dbg_
// CHECK:       {{^}}}
// CHECK-LABEL: define {{.*}} @_Z5showni({{.*}} !dbg
// CHECK:         #dbg_{{declare|value}}({{.*}}![[B:[0-9]+]],
// CHECK-NOT: DISubprogram(name: "hidden"
// CHECK-DAG: ![[B]] = !DILocalVariable(name: "b",
// CHECK-NOT: DISubprogram(name: "hidden"
