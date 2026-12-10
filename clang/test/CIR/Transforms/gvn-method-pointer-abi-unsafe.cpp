// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -clangir-disable-passes -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir.func(cir-gvn{abi-safe-types=false}), \
// RUN:   cir-cxxabi-lowering,cir-call-conv-lowering)' -o %t.ccl.cir
// RUN: cir-translate --cir-to-llvmir %t.ccl.cir -o - | FileCheck %s

// CallConvLowering loads a member function pointer again where a call uses
// it (clang/CIR/Dialect/Transforms/MovedLoads.h). So cir-gvn, even with
// abi-safe-types=false, does not give a later load of one the value stored
// before a write: `take` must get `l.fn`, not `a.fn` after `&C::two` was
// stored there.

struct C {
  int v;
  int one();
  int two();
};
using PM = int (C::*)();
struct M {
  PM fn;
  int x;
};
int take(PM f);

// CHECK-LABEL: define {{.*}}@_Z9twoLocalsP1M(
// CHECK: %[[V:.*]] = load { i64, i64 }, ptr %[[AFN:.*]], align 8
// CHECK: store { i64, i64 } %[[V]], ptr %[[LFN:.*]], align 8
// CHECK: store { i64, i64 } { i64 ptrtoint (ptr @_ZN1C3twoEv to i64), i64 0 }, ptr
// CHECK: %[[A:.*]] = load [2 x i64], ptr %[[LFN]]
// CHECK-NEXT: call {{.*}}@_Z4takeM1CFivE([2 x i64] %[[A]])
int twoLocals(M *p) {
  M a = *p;
  M l;
  l.x = 0;
  l.fn = a.fn;
  a.fn = &C::two;
  int r = take(l.fn);
  return r + take(a.fn);
}
