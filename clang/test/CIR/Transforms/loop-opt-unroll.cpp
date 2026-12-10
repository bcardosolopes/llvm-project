// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,unroll \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -vectorize-slp -emit-llvm -mllvm -clangir-loop-opt=bounds,unroll \
// RUN:   %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM
//
// The unroll transform raises a loop with a constant trip count into
// scf.for, unrolls it with MLIR's full unroll, and folds the induction
// variable of each copy into a constant. It unrolls only when the copies are
// no larger than the loop by a size estimate.

#include "Inputs/loop-opt-std.h"

// The trip count comes from std::array<int, 4>; the copies read the four
// elements at constant offsets, which LLVM's SLP vectorizer turns into one
// vector load and an add-across.
// REMARK: remark: fully unrolled a loop of 4 iterations
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}sumRKNSt3__15arrayIiLm4EEE
// CHECK-NOT: cir.for
// CHECK: cir.return
int sum(const std::array<int, 4> &a) {
  int s = 0;
  for (int x : a)
    s += x;
  return s;
}
// LLVM-LABEL: define {{.*}} @_Z{{[0-9]+}}sumRKNSt3__15arrayIiLm4EEE
// LLVM: load <4 x i32>
// LLVM: call i32 @llvm.vector.reduce.add.v4i32

// A C array with a constant bound; the local array splits into registers
// once every index is a constant.
// REMARK: remark: fully unrolled a loop of 3 iterations
// CHECK-LABEL: cir.func {{.*}} @_Z4dot3PKi
// CHECK-NOT: cir.for
// CHECK-COUNT-3: cir.ptr_stride
// CHECK: cir.return
int dot3(const int *a) {
  int w[3] = {3, 5, 7};
  int s = 0;
  for (int i = 0; i < 3; ++i)
    s += w[i] * a[i];
  return s;
}

// The copies keep the order of the calls.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}callsv
// CHECK-NOT: cir.for
// CHECK: %[[C0:.*]] = cir.const #cir.int<0> : !s32i
// CHECK: cir.call @_Z3usei(%[[C0]])
// CHECK: %[[C1:.*]] = cir.const #cir.int<1> : !s32i
// CHECK: cir.call @_Z3usei(%[[C1]])
void use(int);
void calls() {
  for (int i = 0; i < 2; ++i)
    use(i);
}

// A trip count past the limit stays a loop.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}long_Pi
// CHECK: cir.for
void long_(int *a);
void long_(int *a) {
  for (int i = 0; i < 64; ++i)
    a[i] = i;
}

// A body that would grow more than the loop's own code stays a loop.
// REMARK: remark: not unrolled: 4 iterations cost
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}bigPiS_
// CHECK: cir.for
void big(int *a, int *b);
void big(int *a, int *b) {
  for (int i = 0; i < 4; ++i)
    a[i] = a[i] * b[i] + b[i] / (a[i] | 1) - (b[i] ^ a[i]);
}

// Unsigned bounds past the signed range give a trip count past the limit,
// not a negative one: the loops stay.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}huge_u32v
// CHECK: cir.for
void use_u32(unsigned);
void huge_u32() {
  for (unsigned i = 0; i < 0xfffffff0u; ++i)
    use_u32(i);
}

// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}huge_u64v
// CHECK: cir.for
void use_u64(unsigned long long);
void huge_u64() {
  for (unsigned long long i = 0; i < 0xfffffffffffffff0ull; ++i)
    use_u64(i);
}

// The step after the second iteration wraps the counter to 0, below the
// bound, so the loop does not run twice: it stays.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}wrapsv
// CHECK: cir.for
void wraps() {
  for (unsigned i = 0xfffffff0u; i < 0xfffffffeu; i += 8)
    use_u32(i);
}

// `i != -1` from 0 does not stop at -1, so the loop has no trip count and
// stays.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}ne_belowv
// CHECK: cir.for
void stop_here(int);
void ne_below() {
  for (int i = 0; i != -1; ++i)
    stop_here(i);
}
