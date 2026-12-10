// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -fclangir-inline -fclangir-mem2reg -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -fclangir-inline -fclangir-mem2reg -debug-info-kind=limited \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -fclangir-inline -fclangir-mem2reg -debug-info-kind=line-tables-only \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -fclangir-fat-objects -fclangir-inline -fclangir-mem2reg \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -emit-llvm %s \
// RUN:   -o - | FileCheck %s

// The file and line of a `__builtin_annotation` are its own place, as in
// classic CodeGen, with and without -g and after ClangIR inlines it: the
// lowering reads them through every fused and call-site location.

static inline int wrap(int v) { return __builtin_annotation(v, "inlined"); }

int f(int a) {
  int b = __builtin_annotation(a, "direct");
  return wrap(b) + 1;
}

// CHECK-NOT: <unknown>
// CHECK: c"{{.*}}builtin-annotation-inlined-location.c\00"
// CHECK-NOT: <unknown>
// CHECK-LABEL: define {{.*}}i32 @f(
// CHECK-DAG: call i32 @llvm.annotation.i32.p0({{.*}}, i32 22)
// CHECK-DAG: call i32 @llvm.annotation.i32.p0({{.*}}, i32 19)
