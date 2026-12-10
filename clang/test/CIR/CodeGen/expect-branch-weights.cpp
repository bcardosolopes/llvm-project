// -cir-lower-expect-to-branch-weights does on the LLVM dialect what LLVM's
// LowerExpectIntrinsic does, for ClangIR that skips LLVM's pre-link pipeline.
// The CIR runs check that it gives the branches, switches and selects the
// weights that classic codegen followed by LowerExpectIntrinsic gives them
// (the OGCG run), and that no expect call is left. The LLVM dialect cannot
// hold the "expected" origin of the weights, so only OGCG names it.

// RUN: %clang_cc1 -triple aarch64-unknown-linux-android29 -std=c++20 -O2 \
// RUN:   -fclangir -emit-llvm -disable-llvm-passes \
// RUN:   -mllvm -cir-lower-expect-to-branch-weights %s -o %t.cir.ll
// RUN: FileCheck --input-file=%t.cir.ll %s --check-prefixes=CHECK,CIR \
// RUN:   --implicit-check-not=llvm.expect
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android29 -std=c++20 -O2 \
// RUN:   -fclangir -fclangir-mem2reg -emit-llvm -disable-llvm-passes \
// RUN:   -mllvm -cir-lower-expect-to-branch-weights %s -o %t.cir-m2r.ll
// RUN: FileCheck --input-file=%t.cir-m2r.ll %s --check-prefixes=CHECK,CIR \
// RUN:   --implicit-check-not=llvm.expect
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android29 -std=c++20 -O2 \
// RUN:   -emit-llvm -disable-llvm-passes %s -o %t.og.ll
// RUN: opt -passes=lower-expect -S %t.og.ll -o %t.og.lx.ll
// RUN: FileCheck --input-file=%t.og.lx.ll %s --check-prefixes=CHECK,OGCG \
// RUN:   --implicit-check-not='call {{.*}}@llvm.expect'

// Without the option, the expect calls stay for LowerExpectIntrinsic.
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android29 -std=c++20 -O2 \
// RUN:   -fclangir -emit-llvm -disable-llvm-passes %s -o %t.off.ll
// RUN: FileCheck --input-file=%t.off.ll %s --check-prefix=OFF

extern "C" {
void f1();
void f2();
void f3();

// The first checks follow each weight to its successor; the others check the
// weights in successor order.
// CHECK-LABEL: define {{.*}} @expect_one(
// CHECK: br i1 %{{.*}}, label %[[THEN:[^,]+]], label %{{[^,]+}}, !prof [[LIKELY:![0-9]+]]
// CHECK: {{^}}[[THEN]]:
// CHECK-NEXT: call void @f1()
// OFF-LABEL: define {{.*}} @expect_one(
// OFF: call i64 @llvm.expect.i64(i64 %{{.*}}, i64 1)
// OFF-NOT: !prof
// OFF: ret void
void expect_one(long x) {
  if (__builtin_expect(x, 1))
    f1();
}

// CHECK-LABEL: define {{.*}} @expect_zero(
// CHECK: br i1 %{{.*}}, label %[[THEN:[^,]+]], label %{{[^,]+}}, !prof [[UNLIKELY:![0-9]+]]
// CHECK: {{^}}[[THEN]]:
// CHECK-NEXT: call void @f1()
void expect_zero(long x) {
  if (__builtin_expect(x, 0))
    f1();
}

// CHECK-LABEL: define {{.*}} @expect_five_eq(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
void expect_five_eq(long x) {
  if (__builtin_expect(x, 5) == 5)
    f1();
}

// CHECK-LABEL: define {{.*}} @expect_five_ne(
// CHECK: br i1 %{{.*}}, label %[[THEN:[^,]+]], label %{{[^,]+}}, !prof [[UNLIKELY]]
// CHECK: {{^}}[[THEN]]:
// CHECK-NEXT: call void @f1()
void expect_five_ne(long x) {
  if (__builtin_expect(x, 5) != 5)
    f1();
}

// CHECK-LABEL: define {{.*}} @expect_five_bool(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
void expect_five_bool(long x) {
  if (__builtin_expect(x, 5))
    f1();
}

// CHECK-LABEL: define {{.*}} @expect_negative(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
void expect_negative(long x) {
  if (__builtin_expect(x, -1) == -1)
    f1();
}

// CHECK-LABEL: define {{.*}} @expect_bool(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
int expect_bool(bool b) {
  if (__builtin_expect(b, false))
    return 1;
  return 2;
}

// CHECK-LABEL: define {{.*}} @expect_probability(
// CHECK: br i1 %{{.*}}, label %[[THEN:[^,]+]], label %{{[^,]+}}, !prof [[PROB80:![0-9]+]]
// CHECK: {{^}}[[THEN]]:
// CHECK-NEXT: call void @f1()
void expect_probability(long x) {
  if (__builtin_expect_with_probability(x, 1, 0.8))
    f1();
}

// CHECK-LABEL: define {{.*}} @expect_probability_zero(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[PROB30:![0-9]+]]
void expect_probability_zero(long x) {
  if (__builtin_expect_with_probability(x, 0, 0.3))
    f1();
}

// CHECK-LABEL: define {{.*}} @likely_if(
// CHECK: br i1 %{{.*}}, label %[[THEN:[^,]+]], label %[[ELSE:[^,]+]], !prof [[LIKELY]]
// CHECK: {{^}}[[THEN]]:
// CHECK-NEXT: call void @f1()
// CHECK: {{^}}[[ELSE]]:
// CHECK-NEXT: call void @f2()
void likely_if(int x) {
  if (x > 3) [[likely]]
    f1();
  else
    f2();
}

// CHECK-LABEL: define {{.*}} @unlikely_if(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
void unlikely_if(int x) {
  if (x > 3) [[unlikely]]
    f1();
}

// CHECK-LABEL: define {{.*}} @unlikely_else(
// CHECK: br i1 %{{.*}}, label %[[THEN:[^,]+]], label %[[ELSE:[^,]+]], !prof [[LIKELY]]
// CHECK: {{^}}[[THEN]]:
// CHECK-NEXT: call void @f1()
// CHECK: {{^}}[[ELSE]]:
// CHECK-NEXT: call void @f2()
void unlikely_else(int x) {
  if (x > 3)
    f1();
  else [[unlikely]]
    f2();
}

// CHECK-LABEL: define {{.*}} @likely_else_if(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}{{$}}
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
void likely_else_if(int x) {
  if (x == 1)
    f1();
  else if (x == 2) [[likely]]
    f2();
  else
    f3();
}

// The likelihood of switch cases gives weights without an expect call.
// CHECK-LABEL: define {{.*}} @likely_case(
// CHECK: switch i32 %{{.*}}, label %{{.*}} [
// CHECK: ], !prof [[CASES:![0-9]+]]
void likely_case(int x) {
  switch (x) {
  [[likely]] case 1: f1(); break;
  case 2: f2(); break;
  [[unlikely]] case 3: f3(); break;
  default: break;
  }
}

// CHECK-LABEL: define {{.*}} @expect_switch(
// CHECK: switch i64 %{{.*}}, label %{{.*}} [
// CHECK: ], !prof [[CASE2:![0-9]+]]
void expect_switch(int x) {
  switch (__builtin_expect(x, 2)) {
  case 1: f1(); break;
  case 2: f2(); break;
  default: f3(); break;
  }
}

// CHECK-LABEL: define {{.*}} @expect_switch_default(
// CHECK: switch i64 %{{.*}}, label %{{.*}} [
// CHECK: ], !prof [[DEFAULT:![0-9]+]]
void expect_switch_default(int x) {
  switch (__builtin_expect(x, 9)) {
  case 1: f1(); break;
  case 3: f2(); break;
  default: f3(); break;
  }
}

// The expect call's weights replace those of the case's likelihood.
// CHECK-LABEL: define {{.*}} @expect_switch_likely_case(
// CHECK: switch i64 %{{.*}}, label %{{.*}} [
// CHECK: ], !prof [[CASE2]]
void expect_switch_likely_case(int x) {
  switch (__builtin_expect(x, 3)) {
  [[likely]] case 1: f1(); break;
  case 3: f2(); break;
  default: f3(); break;
  }
}

// CHECK-LABEL: define {{.*}} @expect_switch_probability(
// CHECK: switch i64 %{{.*}}, label %{{.*}} [
// CHECK: ], !prof [[CASEPROB:![0-9]+]]
void expect_switch_probability(int x) {
  switch (__builtin_expect_with_probability(x, 1, 0.9)) {
  case 1: f1(); break;
  case 3: f2(); break;
  default: f3(); break;
  }
}

// CHECK-LABEL: define {{.*}} @and_condition(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
void and_condition(long a, long b) {
  if (__builtin_expect(a, 1) && __builtin_expect(b, 0))
    f1();
}

// CHECK-LABEL: define {{.*}} @or_condition(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
void or_condition(long a, long b) {
  if (__builtin_expect(a, 0) || __builtin_expect(b, 0))
    f1();
}

// CHECK-LABEL: define {{.*}} @nested(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
void nested(long a, long b) {
  if (__builtin_expect(a, 1)) {
    if (__builtin_expect(b, 0))
      f1();
    else
      f2();
  }
}

#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)

// CHECK-LABEL: define {{.*}} @macros(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
void macros(int *p, int x) {
  if (likely(p) && unlikely(x < 0))
    f1();
}

// The expected value comes from a phi: the branch to the incoming value
// that contradicts it is unlikely.
// CHECK-LABEL: define {{.*}} @expect_of_and(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
void expect_of_and(int a, int b) {
  if (__builtin_expect(a && b, 1))
    f1();
}

// CHECK-LABEL: define {{.*}} @expect_of_or(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
void expect_of_or(int a, int b) {
  if (__builtin_expect(a || b, 0))
    f1();
}

// CHECK-LABEL: define {{.*}} @value_use(
// CHECK-NOT: !prof
// CHECK: add nsw i64
// CHECK-NOT: !prof
// CHECK: ret i64
long value_use(long x) {
  return __builtin_expect(x, 1) + 1;
}

// CHECK-LABEL: define {{.*}} @select_use(
// CHECK: select i1 %{{.*}}, i32 3, i32 4, !prof [[UNLIKELY]]
int select_use(long x) {
  return __builtin_expect(x, 0) ? 3 : 4;
}

// CHECK-LABEL: define {{.*}} @conditional_operator(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
int conditional_operator(long x, int a, int b) {
  return __builtin_expect(x > 3, 1) ? a : b;
}

// CHECK-LABEL: define {{.*}} @while_expect(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
void while_expect(long n) {
  while (__builtin_expect(n, 1))
    n = n - 1, f1();
}

// CHECK-LABEL: define {{.*}} @while_likely(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
void while_likely(int n) {
  while (n > 0) [[likely]] {
    f1();
    --n;
  }
}

// CHECK-LABEL: define {{.*}} @for_unlikely(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
void for_unlikely(int n) {
  for (int i = 0; i < n; ++i) [[unlikely]]
    f1();
}

// CHECK-LABEL: define {{.*}} @do_while_expect(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
void do_while_expect(long n) {
  do {
    f1();
    --n;
  } while (__builtin_expect(n, 0));
}
}

// CIR-DAG: [[LIKELY]] = !{!"branch_weights", i32 2000, i32 1}
// CIR-DAG: [[UNLIKELY]] = !{!"branch_weights", i32 1, i32 2000}
// CIR-DAG: [[PROB80]] = !{!"branch_weights", i32 1717986918, i32 429496731}
// CIR-DAG: [[PROB30]] = !{!"branch_weights", i32 1503238554, i32 644245095}
// CIR-DAG: [[CASE2]] = !{!"branch_weights", i32 1, i32 1, i32 2000}
// CIR-DAG: [[DEFAULT]] = !{!"branch_weights", i32 2000, i32 1, i32 1}
// CIR-DAG: [[CASEPROB]] = !{!"branch_weights", i32 107374184, i32 1932735283, i32 107374184}

// OGCG-DAG: [[LIKELY]] = !{!"branch_weights", !"expected", i32 2000, i32 1}
// OGCG-DAG: [[UNLIKELY]] = !{!"branch_weights", !"expected", i32 1, i32 2000}
// OGCG-DAG: [[PROB80]] = !{!"branch_weights", !"expected", i32 1717986918, i32 429496731}
// OGCG-DAG: [[PROB30]] = !{!"branch_weights", !"expected", i32 1503238554, i32 644245095}
// OGCG-DAG: [[CASE2]] = !{!"branch_weights", !"expected", i32 1, i32 1, i32 2000}
// OGCG-DAG: [[DEFAULT]] = !{!"branch_weights", !"expected", i32 2000, i32 1, i32 1}
// OGCG-DAG: [[CASEPROB]] = !{!"branch_weights", !"expected", i32 107374184, i32 1932735283, i32 107374184}

// CHECK-DAG: [[CASES]] = !{!"branch_weights", i32 238609295, i32 715827883, i32 238609295, i32 1}
