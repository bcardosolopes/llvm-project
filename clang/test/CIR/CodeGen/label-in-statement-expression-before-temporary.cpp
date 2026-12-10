// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -emit-llvm %s -o - | FileCheck %s

// The label's scope, the statement expression, ends before the full
// expression builds `T(38u)`. When the scope around the label ends, the
// temporary's cleanup is deeper than the label, and the label keeps its
// depth. At -O2 the locals' lifetime cleanups make this reachable; CIRGen
// used to assert (`innermostScope.encloses(dest.getScopeDepth())`).

struct T { unsigned v; T(unsigned v); ~T(); };

unsigned f(unsigned p) {
  unsigned v2 = p, v4 = p + 4u;
  v2 = (v4 > 29u) && (({ __label__ h; h: v2 + (unsigned)(&&h != 0); }) < T(38u).v);
  return v2;
}
// CHECK-LABEL: define {{.*}} @_Z1fj(
// CHECK:         call void @_ZN1TC1Ej(
// CHECK:         call void @_ZN1TD1Ev(
