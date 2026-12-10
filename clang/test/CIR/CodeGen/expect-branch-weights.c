// C cases of -cir-lower-expect-to-branch-weights; see
// expect-branch-weights.cpp. In C, `a && b` is an int, so an expect of it
// goes through a zext and a sext to the phi.

// RUN: %clang_cc1 -triple aarch64-unknown-linux-android29 -O2 -fclangir \
// RUN:   -emit-llvm -disable-llvm-passes \
// RUN:   -mllvm -cir-lower-expect-to-branch-weights %s -o %t.cir.ll
// RUN: FileCheck --input-file=%t.cir.ll %s --check-prefixes=CHECK,CIR \
// RUN:   --implicit-check-not=llvm.expect
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android29 -O2 -fclangir \
// RUN:   -fclangir-mem2reg -emit-llvm -disable-llvm-passes \
// RUN:   -mllvm -cir-lower-expect-to-branch-weights %s -o %t.cir-m2r.ll
// RUN: FileCheck --input-file=%t.cir-m2r.ll %s --check-prefixes=CHECK,CIR \
// RUN:   --implicit-check-not=llvm.expect
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android29 -O2 \
// RUN:   -emit-llvm -disable-llvm-passes %s -o %t.og.ll
// RUN: opt -passes=lower-expect -S %t.og.ll -o %t.og.lx.ll
// RUN: FileCheck --input-file=%t.og.lx.ll %s --check-prefixes=CHECK,OGCG \
// RUN:   --implicit-check-not='call {{.*}}@llvm.expect'

void f1(void);

// An expected value that is not a constant gives no weights. The inner
// expect call is removed too.
// CHECK-LABEL: define {{.*}} @expected_from_expect(
// CHECK-NOT: !prof
// CHECK: ret void
void expected_from_expect(long x, long y) {
  if (__builtin_expect(x, __builtin_expect(y, 1)))
    f1();
}

// Constants that the translation folds from a conversion.
// CHECK-LABEL: define {{.*}} @expected_double(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY:![0-9]+]]
void expected_double(long x) {
  if (__builtin_expect(x, (long)1.0) == 1)
    f1();
}

// CHECK-LABEL: define {{.*}} @compared_double(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
void compared_double(long x) {
  if (__builtin_expect(x, 2) == (long)2.0)
    f1();
}

// CHECK-LABEL: define {{.*}} @expected_float_compare(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
void expected_float_compare(long x) {
  if (__builtin_expect(x, 1.5 > 1.0) == 1)
    f1();
}

// CHECK-LABEL: define {{.*}} @expected_null(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY:![0-9]+]]
void expected_null(long x) {
  if (__builtin_expect(x, (long)(void *)0))
    f1();
}

// CHECK-LABEL: define {{.*}} @unsigned_eq(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
void unsigned_eq(unsigned long x) {
  if (__builtin_expect(x, 7UL) == 7UL)
    f1();
}

// The phi of `a && b` is reached through a zext and a sext, and through a
// xor for `!(a && b)`.
// CHECK-LABEL: define {{.*}} @expect_of_and(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
void expect_of_and(int a, int b) {
  if (__builtin_expect(a && b, 1))
    f1();
}

// CHECK-LABEL: define {{.*}} @expect_of_not_and(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[LIKELY]]
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[UNLIKELY]]
void expect_of_not_and(int a, int b) {
  if (__builtin_expect(!(a && b), 0))
    f1();
}

// A probability of at most 0.5 makes the expected value the unlikely one.
// CHECK-LABEL: define {{.*}} @probability_of_and(
// CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof [[PROB20:![0-9]+]]
void probability_of_and(int a, int b) {
  if (__builtin_expect_with_probability(a && b, 1, 0.2))
    f1();
}

// CHECK-LABEL: define {{.*}} @select_ne(
// CHECK: select i1 %{{.*}}, i32 10, i32 20, !prof [[UNLIKELY]]
int select_ne(long x) {
  return (__builtin_expect(x, 3) != 3) ? 10 : 20;
}

// CHECK-LABEL: define {{.*}} @switch_no_case(
// CHECK: switch i64 %{{.*}}, label %{{.*}} [
// CHECK-NEXT: ], !prof [[DEFAULT_ONLY:![0-9]+]]
void switch_no_case(int x) {
  switch (__builtin_expect(x, 1)) {
  default:
    f1();
  }
}

// CIR-DAG: [[LIKELY]] = !{!"branch_weights", i32 2000, i32 1}
// CIR-DAG: [[UNLIKELY]] = !{!"branch_weights", i32 1, i32 2000}
// CIR-DAG: [[PROB20]] = !{!"branch_weights", i32 429496731, i32 1717986918}
// CIR-DAG: [[DEFAULT_ONLY]] = !{!"branch_weights", i32 2000}

// OGCG-DAG: [[LIKELY]] = !{!"branch_weights", !"expected", i32 2000, i32 1}
// OGCG-DAG: [[UNLIKELY]] = !{!"branch_weights", !"expected", i32 1, i32 2000}
// OGCG-DAG: [[PROB20]] = !{!"branch_weights", !"expected", i32 429496731, i32 1717986918}
// OGCG-DAG: [[DEFAULT_ONLY]] = !{!"branch_weights", !"expected", i32 2000}
