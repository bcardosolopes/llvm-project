// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir \
// RUN:   --pass-pipeline='builtin.module(cir.func(mem2reg),cir-structured-inline{policy=slot-a})' \
// RUN:   -o - | FileCheck %s
//
// mem2reg first promotes the return slot of `plain`. Under the call's
// cleanup, the inlined body runs in a synthetic `cir.try`, so the value it
// returns goes through a slot of the inlined body, read after that try.

#define AI __attribute__((always_inline)) inline
int ext(int);
struct G {
  G();
  ~G();
};
AI int plain(int x) { return ext(x) + 1; }

// CHECK-LABEL: cir.func {{.*}} @_Z7callerAi(
// CHECK: %[[G:.*]] = cir.alloca !rec_G, !cir.ptr<!rec_G>, ["g", init]
// CHECK-NOT: cir.call {{.*}}@_Z5plaini
// CHECK: %[[RET:.*]] = cir.alloca !s32i, !cir.ptr<!s32i>, ["__inline_retval"]
// CHECK: cir.try synthetic cleanup {
// CHECK: cir.call exception @_Z3exti
// CHECK: cir.store %{{.*}}, %[[RET]]
// CHECK: } unwind {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(%[[G]])
// CHECK-NEXT: cir.resume
// CHECK: %[[V:.*]] = cir.load %[[RET]] : !cir.ptr<!s32i>, !s32i
// CHECK-NEXT: cir.yield %[[V]] : !s32i
int callerA(int x) {
  G g;
  return plain(x);
}
