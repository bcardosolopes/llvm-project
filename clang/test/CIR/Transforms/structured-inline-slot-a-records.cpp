// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a' -o - \
// RUN:   | FileCheck %s
//
// Records passed and returned by value. `T` is not trivial for the purposes
// of calls, so the module's `cir.record_abi` facts say it is passed by the
// address of a temporary the caller owns: the inlined body uses that
// temporary as its parameter, and constructs a returned `T` in the object
// the call initializes. `P` is trivial and is copied as a value.

#define AI __attribute__((always_inline)) inline

struct P { int x, y; };
struct T {
  T *self;
  int v;
  T(int);
  T(const T &);
  ~T();
};

AI int sumP(P p) {
  p.x += 1;
  return p.x + p.y;
}

// CHECK-LABEL: cir.func {{.*}} @_Z4useP1P(
// CHECK-NOT: cir.call {{.*}}@_Z4sumP1P
// CHECK: %[[COPY:.*]] = cir.alloca !rec_P, !cir.ptr<!rec_P>, ["p", init]
// CHECK: cir.store %{{.*}}, %[[COPY]] : !rec_P, !cir.ptr<!rec_P>
// CHECK: cir.return
int useP(P p) { return sumP(p); }

AI int useT(T t) {
  t.v += 5;
  return t.v + (t.self == &t ? 0 : 1000);
}

// The callee's parameter is the caller's temporary: its copy constructor
// runs on it, the inlined body changes it, and the caller destroys it.
// CHECK-LABEL: cir.func {{.*}} @_Z6passesR1T(
// CHECK: %[[TMP:.*]] = cir.alloca !rec_T, !cir.ptr<!rec_T>, ["agg.tmp0"]
// CHECK: cir.call @_ZN1TC1ERKS_(%[[TMP]],
// CHECK-NOT: cir.call {{.*}}@_Z4useT1T
// CHECK-NOT: cir.store {{.*}} : !rec_T, !cir.ptr<!rec_T>
// CHECK: cir.get_member %[[TMP]][1] {name = "v"}
// CHECK: cir.call @_ZN1TD1Ev(%[[TMP]])
int passes(T &t) { return useT(t); }

AI T makeT(int v) {
  T t(v);
  t.v += 1;
  return t;
}

// The returned object is constructed in place, in `n`.
// CHECK-LABEL: cir.func {{.*}} @_Z5makesi(
// CHECK: %[[N:.*]] = cir.alloca !rec_T, !cir.ptr<!rec_T>, ["n", init]
// CHECK-NOT: cir.call {{.*}}@_Z5makeTi
// CHECK: cir.call @_ZN1TC1Ei(%[[N]],
// CHECK-NOT: cir.store {{.*}} : !rec_T, !cir.ptr<!rec_T>
// CHECK: cir.get_member %[[N]][1] {name = "v"}
// CHECK: cir.call @_ZN1TD1Ev(%[[N]])
int makes(int v) {
  T n = makeT(v);
  return n.v;
}

AI P makeP(int a) {
  P p;
  p.x = a;
  p.y = a + 1;
  return p;
}

// A trivial record is returned as a value, which the caller stores: the
// inlined body copies its return slot into the caller's object.
// CHECK-LABEL: cir.func {{.*}} @_Z6makesPi(
// CHECK-NOT: cir.call {{.*}}@_Z5makePi
// CHECK: %[[P:.*]] = cir.alloca !rec_P, !cir.ptr<!rec_P>, ["p", init]
// CHECK: cir.scope {
// CHECK: %[[SLOT:.*]] = cir.alloca !rec_P, !cir.ptr<!rec_P>, ["__retval"]
// CHECK: cir.copy %[[SLOT]] to %[[P]] {{.*}}: !cir.ptr<!rec_P>
// CHECK-NEXT: }
int makesP(int a) {
  P p = makeP(a);
  return p.y;
}
