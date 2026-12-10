// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a}, \
// RUN:   cir.func(cir-structured-mem2reg{forward-members=true \
// RUN:   forward-copies=true forward-copies-whole=true}), \
// RUN:   cir.func(cir-structured-mem2reg{forward-records=true}), \
// RUN:   cir-call-conv-lowering)' -o %t.ccl.cir
// RUN: cir-translate --cir-to-llvmir %t.ccl.cir -o - | FileCheck %s

// `forward-copies-whole` turns `T u = t;` into a store of a load of `*p`,
// and a later `forward-records` run could give that load to the call to
// `sink`, after `clobber`. `forward-records` keeps the local in that case,
// and CallConvLowering stores a moved load at its use. Either way `sink`
// gets the bytes read before `clobber`, never `*p` read again after it.

struct T {
  int a, b;
};
void sink(T);
void clobber(T *);
// A record with a destructor in a signature puts the record facts on the
// module, which forward-copies-whole reads.
struct D {
  ~D();
};
void ownsD(D) {}

// CHECK-LABEL: define {{.*}}void @_Z1fP1T(ptr
// CHECK: load %struct.T, ptr %0
// CHECK: call void @_Z7clobberP1T(ptr
// CHECK-NOT: ptr %0
// CHECK: call void @_Z4sink1T(i64
void f(T *p) {
  T t = *p;
  T u = t;
  clobber(p);
  sink(u);
}
