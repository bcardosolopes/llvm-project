// RUN: %clang_cc1 -std=c++14 -triple aarch64-none-linux-android28 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -std=c++14 -triple aarch64-none-linux-android28 -Oz \
// RUN:   -mconstructor-aliases -mrelocation-model pic -pic-level 2 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s

// The call of __cxa_end_catch that ends a handler may throw when the caught
// exception's destructor may. With no EH scope around the handler, such an
// exception leaves the function, so the call is a plain call, as in classic
// CodeGen. A normal-only cleanup in scope, the stack restore of a
// variable-length array or the end of a variable's lifetime, does not change
// that. Before, it made the call an invoke that unwound to the landing pad
// of the next call on the normal path: here the second try's, so its
// `catch (E &)` caught an exception from the end of the first handler.

struct E {
  E();
  E(const E &);
  ~E() noexcept(false);
};
struct D {
  D();
  ~D();
};
void f();
void g();
void use(int *);

// CHECK-LABEL: define {{.*}} @_Z3vlai(
// CHECK-NOT: invoke void @__cxa_end_catch()
// CHECK: ret void
void vla(int n) {
  int a[n];
  use(a);
  try {
    f();
  } catch (...) {
  }
  try {
    g();
  } catch (E &) {
  }
}

// CHECK-LABEL: define {{.*}} @_Z7addr_ofv(
// CHECK-NOT: invoke void @__cxa_end_catch()
// CHECK: ret void
void addr_of() {
  int x;
  use(&x);
  try {
    f();
  } catch (...) {
  }
  try {
    g();
  } catch (E &) {
  }
}

// An EH cleanup in scope still gets a landing pad that runs it: the end of
// the first handler unwinds to a pad that destroys `d` and resumes.
// CHECK-LABEL: define {{.*}} @_Z5localv(
// CHECK: invoke void @__cxa_end_catch()
// CHECK-NEXT: to label %{{.*}} unwind label %[[PAD:[^ ]+]]
// CHECK: {{^}}[[PAD]]:
// CHECK-NEXT: landingpad
// CHECK-NEXT: cleanup
// CHECK-NEXT: {{^  [^ ]}}
void local() {
  D d;
  try {
    f();
  } catch (...) {
  }
  try {
    g();
  } catch (E &) {
  }
}
