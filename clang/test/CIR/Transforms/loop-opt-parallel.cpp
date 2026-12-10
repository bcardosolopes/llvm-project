// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,parallel,object-model \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,parallel \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=STRICT
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-llvm -mllvm -clangir-loop-opt=bounds,parallel %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM
//
// The parallel transform marks a loop whose iterations touch disjoint memory
// with the `parallel` loop hint, which lowers to llvm.loop.parallel_accesses.

#include "Inputs/loop-opt-std.h"

// Element-wise over a vector's own buffer.
// REMARK: remark: iterations touch disjoint memory: marked parallel
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}scaleRNSt3__16vectorIfNS_9allocatorIfEEEEf
// CHECK: loopHint = {{{.*}}parallel = true
// STRICT: remark: iterations touch disjoint memory: marked parallel
void scale(std::vector<float> &v, float k) {
  for (auto &x : v)
    x *= k;
}
// LLVM-LABEL: define {{.*}} @_Z{{[0-9]+}}scaleRNSt3__16vectorIfNS_9allocatorIfEEEEf
// LLVM: store float {{.*}}, !llvm.access.group ![[G:[0-9]+]]
// LLVM: !{!"llvm.loop.parallel_accesses", ![[G]]}

// Two vectors are one object or own disjoint buffers; either way b[i] and
// a[i] meet only in the same iteration. The bound `a.size()` stays fixed
// while the loop stores into `b` only under `object-model`.
// REMARK: remark: iterations touch disjoint memory: marked parallel
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}addRNSt3__16vectorIiNS_9allocatorIiEEEERKS3_
// CHECK: loopHint = {{{.*}}parallel = true
// STRICT-NOT: remark: iterations touch disjoint memory
void add(std::vector<int> &b, const std::vector<int> &a) {
  for (size_t i = 0; i < a.size(); ++i)
    b[i] += a[i];
}

// Raw pointers may overlap at any distance.
// REMARK: remark: not marked parallel: a dependence between iterations
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}addpPiPKii
// CHECK-NOT: parallel = true
void addp(int *b, const int *a, int n) {
  for (int i = 0; i < n; ++i)
    b[i] += a[i];
}

// A recurrence through memory.
// REMARK: remark: not marked parallel: a dependence between iterations
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}prefixRNSt3__15arrayIiLm8EEE
// CHECK-NOT: parallel = true
void prefix(std::array<int, 8> &a) {
  for (int i = 1; i < 8; ++i)
    a[i] += a[i - 1];
}

// A std::array keeps its elements in the object itself, so `&a[0]` is an
// address of the local. Once it escapes, the analysis no longer assumes that
// a pointer it cannot trace, such as `p`, misses the elements.
// REMARK: remark: not marked parallel: a dependence between iterations
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}escaped_arrayPi
// CHECK-NOT: parallel = true
// CHECK: cir.return
void keep(int *);
void escaped_array(int *p) {
  std::array<int, 8> a;
  keep(&a[0]);
  for (int i = 0; i < 8; ++i)
    a[i] = p[i];
}

// Offsets past 64 bits have no affine form, and the analysis does not
// overflow computing them.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}huge_offsetPli
// CHECK: cir.return
void huge_offset(long *p, int n) {
  for (int i = 0; i < n; ++i)
    p[(long)i * 0x2000000000000001L] = 0;
}
