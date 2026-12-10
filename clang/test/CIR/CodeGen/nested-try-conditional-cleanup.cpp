// An exception that the inner try of two does not catch reaches the outer
// try's unwind region, which runs the cleanups of the enclosing scopes. A
// conditional cleanup there, the destructor of a temporary built in one arm
// of `?:`, must run only if the temporary was built: it tests its flag, as
// the shared dispatch path does.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s

struct G { int id; G(int i) : id(i) {} ~G(); };
void thr();

int f(int k) {
  return (k ? G(1).id : 0) + ({
    try {
      try { thr(); } catch (long) {}
    } catch (short) {}
    0;
  });
}

// CHECK-LABEL: cir.func {{.*}}@_Z1fi(
// CHECK: } catch [type #cir.global_view<@_ZTIs>
// CHECK: } unwind {
// CHECK-NEXT: %[[ACTIVE:.*]] = cir.load {{.*}} : !cir.ptr<!cir.bool>, !cir.bool
// CHECK-NEXT: cir.if %[[ACTIVE]] {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(
