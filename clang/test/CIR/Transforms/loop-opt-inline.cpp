// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-loop-opt=all -mllvm -clangir-loop-opt-remarks \
// RUN:   -Rpass=cir-loop-opt -Rpass-missed=cir-loop-opt %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=all,inline %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-structured-inline %s -o - \
// RUN:   | FileCheck %s --check-prefix=NOLOOP
//
// `-clangir-structured-inline` with its default policy, `fires`, adds the
// loop pass's `inline` entry: each outermost loop with a call is tried with
// its calls inlined, and the inlined loop is kept only if more fusions,
// interchanges or full unrolls then fire. A full unroll counts only if it
// is no larger than the loop as written and the inlined loop. Without the
// loop pass, nothing is inlined.

struct M8 {
  float v[8][8];
  float &at(int r, int c) { return v[r][c]; }
};

// The accessor hides the strides: inlined, the nest interchanges.
// REMARK: remark: interchanged a loop nest so the inner loop strides less
// REMARK: remark: inlined 1 calls in 1 of 1 loops: 1 loop transforms against 0
// CHECK-LABEL: cir.func {{.*}} @_Z6scaleTR2M8
// CHECK-NOT: cir.call @
void scaleT(M8 &a) {
  for (int c = 0; c < 8; ++c)
    for (int r = 0; r < 8; ++r)
      a.at(r, c) *= 2.0f;
}
// NOLOOP-LABEL: cir.func {{.*}} @_Z6scaleTR2M8
// NOLOOP: cir.call @_ZN2M82atEii

static int same(int x) { return x; }

// With the call, unrolling costs more than the loop; inlined, it does not.
// REMARK: remark: fully unrolled a loop of 4 iterations
// REMARK: remark: inlined 1 calls in 1 of 1 loops: 1 loop transforms against 0
// CHECK-LABEL: cir.func {{.*}} @_Z5copy4PiPKi
// CHECK-NOT: cir.call @
void copy4(int *a, const int *b) {
  for (int i = 0; i < 4; ++i)
    a[i] = same(b[i]);
}

static int f5(int a, int b, int c, int d) { return ((a * b + c * d) ^ a) + b; }

// The loop unrolls with its call; inlined, the unrolled loop would be
// larger than the loop as written, so the call stays.
// REMARK: remark: fully unrolled a loop of 2 iterations
// REMARK: remark: kept the calls of 1 loops: inlining fired no more loop transforms
// CHECK-LABEL: cir.func {{.*}} @_Z5quad5Piiii
// CHECK: cir.call @_ZL2f5iiii
// CHECK: cir.call @_ZL2f5iiii
void quad5(int *p, int k1, int k2, int k3) {
  for (int i = 0; i < 2; ++i)
    p[i] = f5(p[i], k1, k2, k3);
}

static int twice(int x) { return 2 * x + 1; }

// Inlining enables no transform that changes the loop's code.
// REMARK: remark: kept the calls of 1 loops: inlining fired no more loop transforms
// CHECK-LABEL: cir.func {{.*}} @_Z3sumPKii
// CHECK: cir.call @_ZL5twicei
int sum(const int *p, int n) {
  int s = 0;
  for (int i = 0; i < n; ++i)
    s += twice(p[i]);
  return s;
}

// Each loop is decided alone: the nest is inlined, the other loop keeps its
// call.
// REMARK: remark: inlined 1 calls in 1 of 2 loops: 1 loop transforms against 0
// CHECK-LABEL: cir.func {{.*}} @_Z3twoR2M8Pii
// CHECK-NOT: cir.call @_ZN2M82atEii
// CHECK: cir.call @_ZL5twicei
// CHECK-NOT: cir.call @_ZN2M82atEii
void two(M8 &a, int *p, int n) {
  for (int c = 0; c < 8; ++c)
    for (int r = 0; r < 8; ++r)
      a.at(r, c) *= 2.0f;
  for (int i = 0; i < n; ++i)
    p[i] = twice(p[i]) + p[i + 1];
}

struct V16 {
  float x[16];
  float &at(int i) { return x[i]; }
};

// Two loops that would fuse only with both inlined keep their calls, since
// each loop is tried alone.
// REMARK: remark: kept the calls of 2 loops: inlining fired no more loop transforms
// CHECK-LABEL: cir.func {{.*}} @_Z5fuse2R3V16
// CHECK: cir.call @_ZN3V162atEi
void fuse2(V16 &a) {
  for (int i = 0; i < 16; ++i)
    a.at(i) *= 2.0f;
  for (int i = 0; i < 16; ++i)
    a.at(i) += 1.0f;
}
