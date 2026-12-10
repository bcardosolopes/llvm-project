// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir \
// RUN:   --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg{forward-records=true}))' \
// RUN:   -o - | FileCheck %s
// RUN: cir-opt %t.cir \
// RUN:   --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg))' \
// RUN:   -o - | FileCheck %s --check-prefix=OFF
//
// A record lands in a local with one whole store and is then read by
// member. With `forward-records` a member read becomes `cir.extract_member`
// of the stored value, and the local goes. A call's record result is
// forwarded only to member reads, and unions and records that hold a
// function's argument stay, for CallConvLowering.

struct Pair {
  int *first;
  int *second;
};

Pair make(int *a, int *b);
void sink(int *);

// CHECK-LABEL: cir.func {{.*}} @_Z6secondPiS_(
// CHECK: %[[V:.*]] = cir.call @_Z4makePiS_(
// CHECK-NOT: cir.alloca !rec_Pair
// CHECK: cir.extract_member %[[V]][1]
// CHECK: cir.return
// OFF-LABEL: cir.func {{.*}} @_Z6secondPiS_(
// OFF: cir.alloca !rec_Pair
int *second(int *a, int *b) {
  Pair r = make(a, b);
  return r.second;
}

// A call's result read whole, here by the return, stays in its local: the
// calling convention lowering takes the address it is stored to as the
// call's return slot.
// CHECK-LABEL: cir.func {{.*}} @_Z6passOnPiS_(
// CHECK: cir.alloca !rec_Pair
Pair passOn(int *a, int *b) { return make(a, b); }

// Passed whole to another call, which the structured inliner can turn into a
// store into the callee's parameter slot: the local stays.
void take(Pair);
// CHECK-LABEL: cir.func {{.*}} @_Z7forwardPiS_(
// CHECK: cir.alloca !rec_Pair
void forward(int *a, int *b) {
  Pair r = make(a, b);
  take(r);
}

union U {
  int *p;
  long n;
};
U makeU();

// `cir.extract_member` reads no union: the local stays.
// CHECK-LABEL: cir.func {{.*}} @_Z8unionMemv(
// CHECK: cir.alloca !rec_U
int *unionMem() {
  U u = makeU();
  return u.p;
}

struct H {
  void *p;
};
struct T {
  H h;
  T(H x);
};

// A record argument's local stays: the calling convention lowering coerces
// the argument through the local its entry block stores it into.
// CHECK-LABEL: cir.func {{.*}} @_ZN1TC2E1H(
// CHECK: cir.alloca !rec_H, !cir.ptr<!rec_H>, ["x", init]
T::T(H x) : h(x) {}

// A read before the store, or a second store, keeps the local.
// CHECK-LABEL: cir.func {{.*}} @_Z15readBeforeStorePiS_(
// CHECK: cir.alloca !rec_Pair
int *readBeforeStore(int *a, int *b) {
  Pair r;
  sink(r.first);
  r = make(a, b);
  return r.second;
}

// An address that escapes keeps the local.
// CHECK-LABEL: cir.func {{.*}} @_Z7escapesPiS_(
// CHECK: cir.alloca !rec_Pair
int *escapes(int *a, int *b) {
  Pair r = make(a, b);
  Pair *p = &r;
  return p->second;
}
