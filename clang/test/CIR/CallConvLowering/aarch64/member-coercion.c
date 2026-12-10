// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O2 -fclangir -fclangir-mem2reg -emit-llvm -disable-llvm-passes -mllvm -clangir-member-coercion %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O2 -fclangir -fclangir-mem2reg -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s --check-prefix=PUNNED
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O2 -fclangir -fclangir-mem2reg -debug-info-kind=constructor -emit-llvm -disable-llvm-passes -mllvm -clangir-member-coercion %s -o - | FileCheck %s --check-prefix=DEBUG
//
// With -clangir-member-coercion, CallConvLowering builds a record's coerced
// value from its members and stores a coerced value member by member, so the
// record's local splits and its members are promoted before LLVM sees them.
// A record with a hole between members, or with a `bool` member, keeps the
// load through a pointer cast. With debug info the lowering runs no mem2reg,
// so member-wise coercion would gain nothing: it stays off, and parameters
// keep their debug variables.

struct P { int a, b; };
struct Q { int a, b, c, d; };
struct R { char a; short b; int c; };
struct H { float x, y; };
void take_p(struct P);
void take_r(struct R);
void take_h(struct H);
struct Q get_q(void);

// CHECK-LABEL: define {{.*}}void @pass_p(i32 {{.*}}%0)
// CHECK-NOT:     alloca
// CHECK:         %[[B:.*]] = mul nsw i32 2, %0
// CHECK:         %[[AZ:.*]] = zext i32 %0 to i64
// CHECK:         %[[BZ:.*]] = zext i32 %[[B]] to i64
// CHECK:         %[[BS:.*]] = shl i64 %[[BZ]], 32
// CHECK:         %[[V:.*]] = or i64 %[[AZ]], %[[BS]]
// CHECK:         call void @take_p(i64 %[[V]])
// PUNNED-LABEL: define {{.*}}void @pass_p(
// PUNNED:         alloca %struct.P
// PUNNED:         load i64, ptr
void pass_p(int x) {
  struct P p = {x, 2 * x};
  take_p(p);
}

// CHECK-LABEL: define {{.*}}i32 @recv_q()
// CHECK-NOT:     alloca
// CHECK:         %[[Q:.*]] = call [2 x i64] @get_q()
// CHECK:         %[[Q0:.*]] = extractvalue [2 x i64] %[[Q]], 0
// CHECK:         %[[A:.*]] = trunc i64 %[[Q0]] to i32
// CHECK:         %[[Q1:.*]] = extractvalue [2 x i64] %[[Q]], 1
// CHECK:         %[[DS:.*]] = lshr i64 %[[Q1]], 32
// CHECK:         %[[D:.*]] = trunc i64 %[[DS]] to i32
// CHECK:         add nsw i32 %[[A]], %[[D]]
// PUNNED-LABEL: define {{.*}}i32 @recv_q()
// PUNNED:         store [2 x i64]
int recv_q(void) {
  struct Q q = get_q();
  return q.a + q.d;
}

// The padding byte between `a` and `b` is a hole: the load stays.
// CHECK-LABEL: define {{.*}}void @pass_r(
// CHECK:         alloca %struct.R
// CHECK:         load i64, ptr
void pass_r(int x) {
  struct R r = {1, 2, x};
  take_r(r);
}

// A `bool` member keeps the load: rebuilt from its parts, the byte would be
// compared with zero and widened again.
struct B { _Bool b; char c; };
void take_b(struct B);
// CHECK-LABEL: define {{.*}}void @pass_b(
// CHECK:         %[[T:.*]] = alloca i64
// CHECK:         alloca %struct.B
// CHECK:         call void @llvm.memcpy
// CHECK:         load i64, ptr %[[T]]
void pass_b(int x) {
  struct B b = {x, 3};
  take_b(b);
}

// A homogeneous floating-point aggregate: each float is its own piece.
// CHECK-LABEL: define {{.*}}void @pass_h(float {{.*}}%0)
// CHECK-NOT:     alloca
// CHECK:         %[[Y:.*]] = fmul float 2.000000e+00, %0
// CHECK:         %[[H0:.*]] = insertvalue [2 x float] undef, float %0, 0
// CHECK:         %[[H1:.*]] = insertvalue [2 x float] %[[H0]], float %[[Y]], 1
// CHECK:         call void @take_h([2 x float] {{.*}}%[[H1]])
void pass_h(float x) {
  struct H h = {x, 2 * x};
  take_h(h);
}

// A function with one return builds the returned value from members. With
// more than one, the returns keep loading the return slot, which LLVM merges
// into one load rather than a select of whole coerced values.
// CHECK-LABEL: define {{.*}}i64 @one_return(i32 {{.*}}%0)
// CHECK-NOT:     alloca
// CHECK:         %[[B:.*]] = add nsw i32 %0, 1
// CHECK:         %[[AZ:.*]] = zext i32 %0 to i64
// CHECK:         %[[BZ:.*]] = zext i32 %[[B]] to i64
// CHECK:         %[[BS:.*]] = shl i64 %[[BZ]], 32
// CHECK:         %[[V:.*]] = or i64 %[[AZ]], %[[BS]]
// CHECK:         ret i64 %[[V]]
struct P one_return(int x) {
  struct P p = {x, x + 1};
  return p;
}

// CHECK-LABEL: define {{.*}}i64 @two_returns(
// CHECK:         alloca %struct.P
// CHECK:         %[[V:.*]] = load i64, ptr
// CHECK:         ret i64 %[[V]]
struct P two_returns(int x) {
  if (x) {
    struct P a = {x, 1};
    return a;
  }
  struct P b = {2, x};
  return b;
}

// A parameter is stored into its local member by member.
// CHECK-LABEL: define {{.*}}i32 @param_p(i64 %0)
// CHECK-NOT:     alloca
// CHECK:         %[[A:.*]] = trunc i64 %0 to i32
// CHECK:         %[[BS:.*]] = lshr i64 %0, 32
// CHECK:         %[[B:.*]] = trunc i64 %[[BS]] to i32
// CHECK:         mul nsw i32 %[[A]], %[[B]]
int param_p(struct P p) { return p.a * p.b; }

// With debug info, the code is the same, and the values of a record
// parameter's members describe its variable, as in classic CodeGen.
// DEBUG-LABEL: define {{.*}}i32 @param_p(i64 %0)
// DEBUG-NOT:     alloca
// DEBUG:         #dbg_value(i32 %{{.*}}, ![[P:[0-9]+]], !DIExpression(DW_OP_LLVM_fragment, 0, 32)
// DEBUG:         #dbg_value(i32 %{{.*}}, ![[P]], !DIExpression(DW_OP_LLVM_fragment, 32, 32)
// DEBUG-LABEL: define {{.*}}@param_h(
// DEBUG-NOT:     alloca
// DEBUG:         #dbg_value(float %{{.*}}, ![[H:[0-9]+]], !DIExpression(DW_OP_LLVM_fragment, 0, 32)
// DEBUG:         #dbg_value(float %{{.*}}, ![[H]], !DIExpression(DW_OP_LLVM_fragment, 32, 32)
// DEBUG-LABEL: define {{.*}}@fwd_p(
// DEBUG-NOT:     alloca
// DEBUG:         #dbg_value(i32 %{{.*}}, ![[V:[0-9]+]], !DIExpression(DW_OP_LLVM_fragment, 0, 32)
// DEBUG-DAG:   ![[P]] = !DILocalVariable(name: "p", arg: 1
// DEBUG-DAG:   ![[H]] = !DILocalVariable(name: "h", arg: 1
// DEBUG-DAG:   ![[V]] = !DILocalVariable(name: "v", arg: 1
float param_h(struct H h) { return h.x + h.y; }
struct P fwd_p(struct P v) { return v; }
