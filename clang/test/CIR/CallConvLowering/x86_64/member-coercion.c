// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O2 -fclangir -fclangir-mem2reg -emit-llvm -disable-llvm-passes -mllvm -clangir-member-coercion %s -o - | FileCheck %s
//
// With -clangir-member-coercion, a record passed as one `i64` on x86_64 is
// built from its members. A record split into two arguments keeps its local:
// CallConvLowering passes each half through a pointer cast.

struct P { int a, b; };
struct Q { int a, b, c, d; };
void take_p(struct P);
void take_q(struct Q);

// CHECK-LABEL: define {{.*}}void @pass_p(i32 {{.*}}%0)
// CHECK-NOT:     alloca
// CHECK:         %[[B:.*]] = mul nsw i32 2, %0
// CHECK:         %[[AZ:.*]] = zext i32 %0 to i64
// CHECK:         %[[BZ:.*]] = zext i32 %[[B]] to i64
// CHECK:         %[[BS:.*]] = shl i64 %[[BZ]], 32
// CHECK:         %[[V:.*]] = or i64 %[[AZ]], %[[BS]]
// CHECK:         call void @take_p(i64 %[[V]])
void pass_p(int x) {
  struct P p = {x, 2 * x};
  take_p(p);
}

// CHECK-LABEL: define {{.*}}void @pass_q(
// CHECK:         alloca %struct.Q
// CHECK:         call void @take_q(i64 %{{.*}}, i64 %{{.*}})
void pass_q(int x) {
  struct Q q = {x, 1, 2, x};
  take_q(q);
}
