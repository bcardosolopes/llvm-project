// On a throw's unwind path, a conditional cleanup, the destructor of a
// temporary built in one arm of `?:`, runs only if the temporary was built.
// Classic codegen tests the cleanup's flag there; ClangIR did not on these
// paths, which have no enclosing try.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s

struct G { int id; G(int i); ~G(); };
struct B { virtual ~B(); };
struct D : B { int x; };

// A throw in the same full-expression.
int inFullExpr(int k) {
  return (k ? G(1).id : 0) + ({ if (k < 5) throw 1u; 0; });
}

// A temporary in the throw's operand.
void inOperand(int k) { throw (k & 1) ? G(280).id + 0u : 5u; }

// A reference dynamic_cast, which throws std::bad_cast.
int inDynamicCast(int k, B &b) {
  return (k ? G(2).id : 0) + dynamic_cast<D &>(b).x;
}

// The same, inside a try that does not catch std::bad_cast.
int inDynamicCastTry(int k, B &b) {
  try {
    return (k ? G(3).id : 0) + dynamic_cast<D &>(b).x;
  } catch (long) {
    return -1;
  }
}

// CHECK-LABEL: cir.func {{.*}}@_Z10inFullExpri(
// CHECK: cir.try synthetic
// CHECK: } unwind {
// CHECK-NEXT: %[[A1:.*]] = cir.load {{.*}} : !cir.ptr<!cir.bool>, !cir.bool
// CHECK-NEXT: cir.if %[[A1]] {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(

// CHECK-LABEL: cir.func {{.*}}@_Z9inOperandi(
// CHECK: cir.call exception @__cxa_throw(
// CHECK: %[[A2:.*]] = cir.load {{.*}} : !cir.ptr<!cir.bool>, !cir.bool
// CHECK-NEXT: cir.if %[[A2]] {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(

// CHECK-LABEL: cir.func {{.*}}@_Z13inDynamicCastiR1B(
// CHECK: cir.try synthetic
// CHECK: } unwind {
// CHECK-NEXT: %[[A3:.*]] = cir.load {{.*}} : !cir.ptr<!cir.bool>, !cir.bool
// CHECK-NEXT: cir.if %[[A3]] {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(

// CHECK-LABEL: cir.func {{.*}}@_Z16inDynamicCastTryiR1B(
// CHECK: cir.call exception @__cxa_bad_cast() {{.*}} cleanup {
// CHECK-NEXT: %[[A4:.*]] = cir.load {{.*}} : !cir.ptr<!cir.bool>, !cir.bool
// CHECK-NEXT: cir.if %[[A4]] {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(
