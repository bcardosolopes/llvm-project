// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -clangir-disable-passes -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg{forward-members=true forward-copies=true \
// RUN:   forward-copies-whole=true split-copies=true}), \
// RUN:   cir-cxxabi-lowering, cir-call-conv-lowering)' -o %t.ccl.cir
// RUN: cir-translate --cir-to-llvmir %t.ccl.cir -o - | FileCheck %s

// The forwarding mem2reg here runs before CXXABI lowering, where a member
// function pointer is still a `!cir.method`. CallConvLowering loads a member
// function pointer again at the call and does not store it there first
// (clang/CIR/Dialect/Transforms/MovedLoads.h). So forward-copies and
// forward-members must not give `take` a load of `p->fn` from before
// `clobberM`: the local stays, and `take` gets the pointer read from it.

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
void clobberM(M *p);

// CHECK-LABEL: define {{.*}}@_Z6copiedP1M(ptr
// CHECK: %[[L:.*]] = alloca %struct.M
// CHECK: call void @_Z8clobberMP1M(ptr {{.*}}%0)
// CHECK-NEXT: %[[F:.*]] = getelementptr {{.*}}%struct.M, ptr %[[L]], i32 0, i32 0
// CHECK-NEXT: %[[V:.*]] = load [2 x i64], ptr %[[F]]
// CHECK-NEXT: call {{.*}}@_Z4takeM1CFivE([2 x i64] %[[V]])
int copied(M *p) {
  M l = *p;
  clobberM(p);
  return take(l.fn);
}

// CHECK-LABEL: define {{.*}}@_Z6storedP1M(ptr
// CHECK: %[[L:.*]] = alloca %struct.M
// CHECK: call void @_Z8clobberMP1M(ptr {{.*}}%0)
// CHECK-NEXT: %[[F:.*]] = getelementptr {{.*}}%struct.M, ptr %[[L]], i32 0, i32 0
// CHECK-NEXT: %[[V:.*]] = load [2 x i64], ptr %[[F]]
// CHECK-NEXT: call {{.*}}@_Z4takeM1CFivE([2 x i64] %[[V]])
int stored(M *p) {
  M l;
  l.x = 0;
  l.fn = p->fn;
  clobberM(p);
  return take(l.fn);
}
