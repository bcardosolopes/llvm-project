// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -fclangir-inline -fclangir-mem2reg -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -fclangir-inline -fclangir-mem2reg -debug-info-kind=limited \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -fclangir-inline -fclangir-mem2reg -fclangir-fat-objects \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -emit-llvm %s \
// RUN:   -o - | FileCheck %s

// An annotated field's annotation names the field's file and line, as in
// classic CodeGen, also after ClangIR inlines the access: the lowering reads
// the place through every fused and call-site location.

struct S {
  int plain;
  __attribute__((annotate("field_ann"))) int annotated;
};

static inline int get(struct S *s) { return s->annotated; }

// CHECK: c"{{.*}}annotate-field-inlined-location.c\00"
// CHECK-LABEL: define {{.*}}i32 @f(
// CHECK: call ptr @llvm.ptr.annotation.p0.p0({{.*}}, i32 18, ptr null)
int f(struct S *s) { return get(s) + 1; }

// CHECK-LABEL: define {{.*}}i32 @g(
// CHECK: call ptr @llvm.ptr.annotation.p0.p0({{.*}}, i32 18, ptr null)
int g(struct S *s) { return s->annotated; }
