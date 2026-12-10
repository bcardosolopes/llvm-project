// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,fuse,object-model \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,fuse \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=STRICT
//
// The fuse transform raises two adjacent loops over the same iteration space
// into scf.for, fuses them with MLIR's sibling fusion, and lowers the result
// back to one cir.for with a local induction variable. Two vectors either
// are one object or own disjoint buffers; with `object-model`, a store into
// a vector of `int` also leaves the header of another vector unchanged.
// Without it, that vector could be raw storage for the other one.

#include "Inputs/loop-opt-std.h"

// Two range-for loops over one vector: the second reads each element after
// the first wrote it, in the same iteration.
// REMARK: remark: fused with the loop before
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}scale_sumRNSt3__16vectorIfNS_9allocatorIfEEEEf
// CHECK:      %[[IDX:.*]] = cir.alloca !s64i, !cir.ptr<!s64i>, ["loop.idx"]
// CHECK:      cir.for : cond {
// CHECK:      } body {
// CHECK:        cir.binop(mul
// CHECK:        cir.binop(add
// CHECK:      } step {
// CHECK-NOT:  cir.for
// CHECK:      cir.return
// STRICT: remark: fused with the loop before
float scale_sum(std::vector<float> &v, float k) {
  for (auto &x : v)
    x *= k;
  float s = 0;
  for (float x : v)
    s += x;
  return s;
}

// Counted loops bounded by one vector's size, over two vectors. The vectors
// are either one object, and the accesses line up, or own disjoint buffers.
// REMARK: remark: fused with the loop before
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}copyRNSt3__16vectorIiNS_9allocatorIiEEEES4_
// CHECK:      cir.for : cond {
// CHECK-NOT:  cir.for
// CHECK:      cir.return
// STRICT-NOT: remark: fused
void copy(std::vector<int> &a, std::vector<int> &b) {
  for (size_t i = 0; i < a.size(); ++i)
    a[i] = (int)i;
  for (size_t i = 0; i < a.size(); ++i)
    b[i] = a[i] + 1;
}

// The second loop reads the element the first wrote one iteration earlier;
// both start at 1 and stop at the same size().
// REMARK: remark: fused with the loop before
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}read_back
// CHECK:      cir.for : cond {
// CHECK-NOT:  cir.for
// CHECK:      cir.return
void read_back(std::vector<int> &a, std::vector<int> &b) {
  for (size_t i = 1; i < a.size(); ++i)
    a[i] = (int)i;
  for (size_t i = 1; i < a.size(); ++i)
    b[i] = a[i - 1];
}

// Raw pointers may overlap at any distance: b[i] may be a[i + 1].
// REMARK: remark: not fused with the loop before: a dependence the analysis cannot order
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}raw_pointers
// CHECK-COUNT-2: cir.for
void raw_pointers(int *a, int *b, int n) {
  for (int i = 0; i < n; ++i)
    a[i] = i;
  for (int i = 0; i < n; ++i)
    b[i] = a[i];
}

// The second loop reads an element the first writes one iteration later.
// REMARK: remark: not fused with the loop before: the second loop reads ahead of what the first writes
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}reads_nextPi
// CHECK-COUNT-2: cir.for
void reads_next(int *a) {
  int t[64];
  for (int i = 0; i < 63; ++i)
    t[i] = a[i];
  for (int i = 0; i < 63; ++i)
    a[i] = t[i + 1];
}

// A call the analysis cannot see into orders everything.
void ext(int);
// REMARK: remark: not fused with the loop before: a loop makes a call the analysis cannot see into
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}callsPii
// CHECK-COUNT-2: cir.for
void calls(int *a, int n) {
  for (int i = 0; i < 8; ++i)
    ext(a[i]);
  for (int i = 0; i < 8; ++i)
    a[i] = 0;
}

// Different trip counts are not fused.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}two_trips
// CHECK-COUNT-2: cir.for
void two_trips(int *a, int *b) {
  for (int i = 0; i < 8; ++i)
    a[i] = 0;
  for (int i = 0; i < 9; ++i)
    b[i] = 0;
}

// A bound wider than the induction variable is clamped to the variable's
// range before it narrows, so a negative `n` that would truncate to a
// positive one runs no iteration.
// STRICT: remark: fused with the loop before
// CHECK-LABEL: cir.func {{.*}} @_Z8wide_twol
// CHECK: cir.select if
// CHECK: cir.select if
// CHECK: cir.for
// CHECK-NOT: cir.for
// CHECK: cir.return
void sink2(int *, int *);
void wide_two(long n) {
  int a[8], b[8];
  for (int i = 0; i < n; ++i)
    a[i] = 7;
  for (int i = 0; i < n; ++i)
    b[i] = 8;
  sink2(a, b);
}

// An inclusive bound gets its 1 after narrowing, so it is clamped to
// [lb - 1, INT_MAX - 1]: `i <= n` with n = -1 runs no iteration.
// STRICT: remark: fused with the loop before
// CHECK-LABEL: cir.func {{.*}} @_Z9wide_incll
// CHECK: cir.const #cir.int<-1> : !s64i
// CHECK: cir.select if
// CHECK: cir.const #cir.int<2147483646> : !s64i
// CHECK: cir.select if
// CHECK: cir.for
// CHECK-NOT: cir.for
// CHECK: cir.return
void wide_incl(long n) {
  int a[8], b[8];
  for (int i = 0; i <= n; ++i)
    a[i] = 7;
  for (int i = 0; i <= n; ++i)
    b[i] = 8;
  sink2(a, b);
}

// An unsigned bound is never below the start minus 1 when that is -1: only
// the upper clamp applies, so `i <= n` with an unsigned n runs n + 1 times.
// STRICT: remark: fused with the loop before
// CHECK-LABEL: cir.func {{.*}} @_Z11wide_incl_um
// CHECK-NOT: cir.select
// CHECK: cir.const #cir.int<2147483646> : !u64i
// CHECK: cir.select if
// CHECK-NOT: cir.select
// CHECK: cir.const #cir.int<2147483646> : !u64i
// CHECK: cir.select if
// CHECK-NOT: cir.select
// CHECK: cir.for
// CHECK-NOT: cir.for
// CHECK: cir.return
void wide_incl_u(unsigned long n) {
  int a[8], b[8];
  for (int i = 0; i <= n; ++i)
    a[i] = 7;
  for (int i = 0; i <= n; ++i)
    b[i] = 8;
  sink2(a, b);
}
