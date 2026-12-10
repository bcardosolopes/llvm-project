// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a remarks=true' \
// RUN:   -o %t.out.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.out.cir %s
// RUN: cir-opt %t.cir \
// RUN:   -cir-structured-inline='policy=slot-a threshold=0 drop-unused=true' \
// RUN:   -o - | FileCheck %s --check-prefix=DROP
// RUN: cir-opt %t.cir \
// RUN:   -cir-structured-inline='policy=slot-a inline-class-ops=true' \
// RUN:   -o - | FileCheck %s --check-prefix=CLASS
//
// What policy `slot-a` inlines: always_inline callees, callees of at most
// `threshold` weighted size, and discardable callees with one use. Larger
// callees with several uses, recursive calls, and callees with vtable
// operations stay calls.

int ext(int);

inline int small(int x) { return x * 3 + 1; }

inline int large(int x) {
  return ext(x) + ext(x + 1) + ext(x + 2) + ext(x + 3) + ext(x + 4);
}

static int onlyOnce(int x) {
  return ext(x) + ext(x * 2) + ext(x * 3) + ext(x * 4) + ext(x * 5);
}

int fact(int n) { return n < 2 ? 1 : n * fact(n - 1); }

// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _Z5smalli (size)
// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _ZL8onlyOncei (only use)
// REMARK-NOT: inlined _Z5largei
// REMARK-NOT: inlined _Z4facti
// CHECK-LABEL: cir.func {{.*}} @_Z3usei(
// CHECK-NOT: cir.call @_Z5smalli
// CHECK-NOT: cir.call @_ZL8onlyOncei
// CHECK: cir.call @_Z5largei
// CHECK: cir.call @_Z5largei
// CHECK: cir.call @_Z4facti
int use(int x) {
  return small(x) + small(x + 2) + large(x) + large(x + 1) + onlyOnce(x) +
         fact(x);
}

// With threshold 0 only the single-use rule fires, and `drop-unused` erases
// the callee it leaves without a reference; `small` keeps its calls.
// DROP: cir.func {{.*}} @_Z5smalli
// DROP-NOT: cir.func {{.*}} @_ZL8onlyOncei
// DROP-LABEL: cir.func {{.*}} @_Z3usei(
// DROP: cir.call @_Z5smalli
// DROP: cir.call @_Z5smalli

struct Base {
  virtual int get() const;
  int v;
};
struct Derived : Base {
  __attribute__((always_inline)) Derived(int x) { v = x; }
  int get() const override;
};

// The base-object constructor stores the vtable pointer, which the class
// passes key on; the complete-object constructor that calls it inlines.
// REMARK-DAG: remark: [CIR-PASS-MISSED:cir-structured-inline] kept _ZN7DerivedC2Ei: class operation
// CHECK-LABEL: cir.func {{.*}} @_Z4makei(
// CHECK-NOT: cir.call @_ZN7DerivedC1Ei
// CHECK: cir.call @_ZN7DerivedC2Ei
// CLASS-LABEL: cir.func {{.*}} @_Z4makei(
// CLASS-NOT: cir.call @_ZN7DerivedC{{[12]}}Ei
// CLASS: cir.vtable.address_point
int make(int x) {
  Derived d(x);
  return d.v;
}
