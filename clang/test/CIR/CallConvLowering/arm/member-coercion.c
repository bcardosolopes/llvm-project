// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -O2 -fclangir -fclangir-mem2reg -emit-llvm -disable-llvm-passes -mllvm -clangir-member-coercion %s -o - | FileCheck %s
//
// With -clangir-member-coercion, a record passed as `[N x i32]` on armv7 is
// built from its members and taken apart member by member, so that its local
// is promoted before LLVM sees it.

struct Q { int a, b, c, d; };
void take_q(struct Q);

// CHECK-LABEL: define {{.*}}void @pass_q(i32 {{.*}}%0)
// CHECK-NOT:     alloca
// CHECK:         %[[A:.*]] = insertvalue [4 x i32] undef, i32 %0, 0
// CHECK:         %[[B:.*]] = insertvalue [4 x i32] %[[A]], i32 1, 1
// CHECK:         %[[C:.*]] = insertvalue [4 x i32] %[[B]], i32 2, 2
// CHECK:         %[[D:.*]] = insertvalue [4 x i32] %[[C]], i32 %0, 3
// CHECK:         call void @take_q([4 x i32] %[[D]])
void pass_q(int x) {
  struct Q q = {x, 1, 2, x};
  take_q(q);
}

// CHECK-LABEL: define {{.*}}i32 @param_q([4 x i32] %0)
// CHECK-NOT:     alloca
// CHECK:         %[[A:.*]] = extractvalue [4 x i32] %0, 0
// CHECK:         %[[D:.*]] = extractvalue [4 x i32] %0, 3
// CHECK:         add nsw i32 %[[A]], %[[D]]
int param_q(struct Q q) { return q.a + q.d; }
