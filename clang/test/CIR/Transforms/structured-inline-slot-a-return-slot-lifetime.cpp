// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a})' \
// RUN:   -o - | FileCheck %s
//
// `r` stays in memory, since the handler writes it. `g` ends with a load of
// `r`, then `r`'s `cir.lifetime.end`, then the return of the loaded value.
// The inlined body must read `r` before its lifetime ends, as `g` does; read
// again at the end of the inlined body, the load would come after the end.

__attribute__((noinline)) unsigned may_throw(unsigned x) {
  if (x % 7 == 3)
    throw (int)x;
  return x + 1;
}

__attribute__((always_inline)) inline unsigned g(unsigned x) {
  unsigned r = x;
  try {
    r += may_throw(x);
  } catch (int e) {
    r ^= (unsigned)e;
  }
  return r;
}

// CHECK-LABEL: cir.func {{.*}} @_Z1fj(
// CHECK: %[[R:.*]] = cir.alloca !u32i, !cir.ptr<!u32i>, ["r", init]
// CHECK: cir.lifetime.end %[[R]]
// CHECK-NEXT: cir.resume
// CHECK: %[[V:.*]] = cir.load {{.*}}%[[R]] :
// CHECK-NEXT: cir.lifetime.end %[[R]]
// CHECK-NEXT: cir.yield %[[V]]
unsigned f(unsigned x) { return g(x + 3); }
