// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-llvm \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=slot-a %s -o - | FileCheck %s
//
// In the compile's own ClangIR pipeline the policy runs before
// LoweringPrepare, while a reference `dynamic_cast` is still a `cir.dyn_cast`
// that throws `std::bad_cast` only once lowered. Inlining `pure` elsewhere in
// `f` must not turn the `cir.try` around the cast into a scope.

struct B {
  virtual ~B();
};
struct Dd : B {};
static int pure(int x) { return x * 3; }

// CHECK-LABEL: define {{.*}} @_Z1fP1B(
// CHECK: invoke void @__cxa_bad_cast()
int f(B *b) {
  int r = pure(1);
  try {
    (void)dynamic_cast<Dd &>(*b);
  } catch (...) {
    r += 100;
  }
  return r;
}
