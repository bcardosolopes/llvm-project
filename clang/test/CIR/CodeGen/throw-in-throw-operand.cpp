// A throw in the operand of another throw, with no try around them. The
// inner throw's synthetic try runs only the cleanups pushed while the outer
// operand is evaluated, then resumes into the outer synthetic try, which runs
// the function's own cleanups. Each runs once; classic codegen destroys `l`
// once too.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s

struct G { int id; G(int i); ~G(); };
struct B { virtual ~B(); };
struct D : B { int x; };

void inOperand(int k) {
  G l(2);
  throw ({ if (k) throw 22u; 2u; });
}

void castInOperand(B &b) {
  G l(1);
  throw dynamic_cast<D &>(b).x + 0u;
}

// A user try in the operand whose handler does not match: its unwind region
// runs only the cleanups pushed in the operand, then resumes into the outer
// synthetic try.
void tryInOperand(int k) {
  G l(3);
  throw ({ try { if (k) throw 1.5; } catch (int) {} 2u; });
}

// CHECK-LABEL: cir.func {{.*}}@_Z9inOperandi(
// CHECK: cir.try synthetic
// CHECK: cir.try synthetic
// CHECK: } unwind {
// CHECK-NOT: @_ZN1GD1Ev
// CHECK: cir.resume
// CHECK: } unwind {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(

// CHECK-LABEL: cir.func {{.*}}@_Z13castInOperandR1B(
// CHECK: cir.try synthetic
// CHECK: cir.try synthetic
// CHECK: } unwind {
// CHECK-NOT: @_ZN1GD1Ev
// CHECK: cir.resume
// CHECK: } unwind {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(

// CHECK-LABEL: cir.func {{.*}}@_Z12tryInOperandi(
// CHECK: cir.try synthetic
// CHECK: } catch [type #cir.global_view<@_ZTIi>
// CHECK: } unwind {
// CHECK-NOT: @_ZN1GD1Ev
// CHECK: cir.resume
// CHECK: } unwind {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(
