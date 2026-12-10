// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,licm \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,licm,object-model \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o %t.om.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OMREMARK
// RUN: FileCheck --input-file=%t.om.cir %s --check-prefix=OM
//
// The licm transform moves out of a loop the loads that run in every
// iteration, read memory the loop cannot write, and are always readable.
// A vector's buffer was allocated after the object that holds the vector,
// so stores into it leave that object's members unchanged. With
// `object-model`, a vector of scalars wider than a byte also holds no member
// of any other record. C++ guarantees that, but code built without strict
// aliasing may use such a vector as raw storage, so it is opt-in.

#include "Inputs/loop-opt-std.h"

struct Owner {
  std::vector<float> items;
  float scale;
  void run();
};

// The vector is a member of `*this`: `scale` cannot be in its buffer.
// CHECK-LABEL: cir.func {{.*}} @_ZN5Owner3runEv
// CHECK:      {name = "scale"}
// CHECK:      cir.for : cond {
// CHECK:      } body {
// CHECK-NOT:    {name = "scale"}
// CHECK:      } step {
// REMARK: remark: moved 1 load(s) the loop cannot change out of it
void Owner::run() {
  for (auto &x : items)
    x *= scale;
}

struct Scaler {
  float scale;
  int count;
  float bias;
  void apply(std::vector<float> &v);
  void apply_ptr(float *p, int n);
  void apply_bytes(std::vector<unsigned char> &v);
  int fill(std::vector<int> &v);
};

// Another vector: `*this` could live in its buffer unless the object-model
// rule holds.
// CHECK-LABEL: cir.func {{.*}} @_ZN6Scaler5applyERNSt3__16vectorIfNS0_9allocatorIfEEEE
// CHECK:      cir.for : cond {
// CHECK:      } body {
// CHECK:        {name = "scale"}
// CHECK:      } step {
// OM-LABEL:   cir.func {{.*}} @_ZN6Scaler5applyERNSt3__16vectorIfNS0_9allocatorIfEEEE
// OM:         {name = "scale"}
// OM:         {name = "bias"}
// OM:         cir.for : cond {
// OM:         } body {
// OM-NOT:       {name = "scale"}
// OM-NOT:       {name = "bias"}
// OM:         } step {
// OMREMARK: remark: moved 2 load(s) the loop cannot change out of it
// REMARK-NOT: remark: moved 2
void Scaler::apply(std::vector<float> &v) {
  for (auto &x : v)
    x = x * scale + bias;
}

// A store through a raw pointer may hit `scale`.
// OM-LABEL:   cir.func {{.*}} @_ZN6Scaler9apply_ptrEPfi
// OM:         cir.for : cond {
// OM:         } body {
// OM:           {name = "scale"}
// OM:         } step {
void Scaler::apply_ptr(float *p, int n) {
  for (int i = 0; i < n; ++i)
    p[i] = p[i] * scale;
}

// A byte buffer can hold any object, so it may hold `*this`.
// OM-LABEL:   cir.func {{.*}} @_ZN6Scaler11apply_bytes
// OM:         cir.for : cond {
// OM:         } body {
// OM:           {name = "count"}
// OM:         } step {
void Scaler::apply_bytes(std::vector<unsigned char> &v) {
  for (auto &x : v)
    x = (unsigned char)(x + count);
}

// The bound `count` is a member: under the object-model rule it moves out of
// the condition, and the loop raises with a bound that is a value.
// OM-LABEL:   cir.func {{.*}} @_ZN6Scaler4fillERNSt3__16vectorIiNS0_9allocatorIiEEEE
// OM:         {name = "count"}
// OM:         cir.for : cond {
// OM-NOT:       {name = "count"}
// OM:         } body {
// OMREMARK: remark: moved the loop bound out of the condition
int Scaler::fill(std::vector<int> &v) {
  int s = 0;
  for (int i = 0; i < count; ++i) {
    v[i] = i;
    s += i;
  }
  return s;
}

// `rows[ch]` is indexed by the outer `ch < rows.size()` induction variable:
// `bounds` replaces it by `ptr_stride` on the hoisted `rows.__data_`.
// REMARK: remark: replaced 1 checked operator[] call(s) by element addresses
// CHECK-LABEL: cir.func {{.*}} @_Z10scale_rowsNSt3__14span
// CHECK:      cir.for : cond {
// CHECK-NOT:  cir.call @_ZNKSt3__14spanINS_5arrayIfLm8EEEEixEm
// CHECK:      cir.return
void scale_rows(std::span<std::array<float, 8>> rows,
                const std::array<float, 8> &g) {
  for (size_t ch = 0; ch < rows.size(); ++ch)
    for (size_t k = 0; k < 8; ++k)
      rows[ch][k] *= g[k];
}

// When the outer bound is not `rows.size()`, `rows[ch]` stays a checked call
// whose operands and span do not change in the inner loop (which runs eight
// times): `licm` moves the call out of the inner loop.
// REMARK: remark: moved 1 container accessor call(s) the loop cannot change out of it
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}scale_rows_n
// CHECK:      cir.call @_ZNKSt3__14spanINS_5arrayIfLm8EEEEixEm
// CHECK:      cir.for : cond {
// CHECK-NOT:  cir.call @_ZNKSt3__14spanINS_5arrayIfLm8EEEEixEm
// CHECK:      cir.return
void scale_rows_n(std::span<std::array<float, 8>> rows, size_t n,
                  const std::array<float, 8> &g) {
  for (size_t ch = 0; ch < n; ++ch)
    for (size_t k = 0; k < 8; ++k)
      rows[ch][k] *= g[k];
}
