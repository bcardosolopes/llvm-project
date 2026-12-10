// -fclangir-classic-eval-order emits an array subscript's base before its
// index when the base is written first, as classic CodeGen does, so both
// arms of `c ? &p->a[p->n - i] : p->a` start with the same load of `p->a`.

// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-mem2reg -fclangir-classic-eval-order -emit-llvm \
// RUN:   %s -o - | FileCheck %s --check-prefix=FIX
// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-mem2reg -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=DEFAULT

struct S {
  int n;
  int *a;
};

int *pick(struct S *p, int i) { return &p->a[p->n - i]; }
// FIX-LABEL: define {{.*}} @pick(
// FIX:       getelementptr {{.*}}%struct.S, ptr %{{.*}}, i32 0, i32 1
// FIX:       getelementptr {{.*}}%struct.S, ptr %{{.*}}, i32 0, i32 0
// FIX:       sub nsw i32
// DEFAULT-LABEL: define {{.*}} @pick(
// DEFAULT:   getelementptr {{.*}}%struct.S, ptr %{{.*}}, i32 0, i32 0
// DEFAULT:   sub nsw i32
// DEFAULT:   getelementptr {{.*}}%struct.S, ptr %{{.*}}, i32 0, i32 1

// An index written first is still emitted first.
int index_first(int *a, int i) { return (i + 1)[a]; }
// FIX-LABEL: define {{.*}} @index_first(
// FIX:       add nsw i32
// FIX:       getelementptr inbounds i32, ptr
