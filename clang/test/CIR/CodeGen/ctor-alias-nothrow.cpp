// RUN: %clang_cc1 -std=c++17 -triple aarch64-none-linux-android29 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -mconstructor-aliases -emit-cir \
// RUN:   -mmlir -mlir-print-local-scope %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=IFUNC --input-file=%t.cir

// A complete-object structor emitted as an alias of the base-object one, or
// an ifunc, has no body, so the late nothrow inference must not mark it
// nothrow: S::S() and impl() can throw, and a reader of the alias's
// attributes would drop the landing pad.

int puts(const char *);
void may_throw();
struct S {
  S();
  ~S();
  int x;
};
S::S() { may_throw(); x = 1; }
S::~S() {}

int f() {
  try {
    S s;
    return s.x;
  } catch (...) {
    puts("caught");
    return 7;
  }
}

// CHECK: cir.func {{.*}}@_ZN1SC2Ev(
// CHECK-NOT: #cir.nothrow
// CHECK-SAME: {{ \{$}}
// CHECK: cir.func {{.*}}@_ZN1SC1Ev({{.*}}alias(@_ZN1SC2Ev)
// CHECK-NOT: #cir.nothrow
// CHECK-SAME: loc(
// CHECK: cir.call exception @_ZN1SC1Ev(

extern "C" void impl();
extern "C" void (*resolve())() { return impl; }
extern "C" void g() __attribute__((ifunc("resolve")));

int h() {
  try {
    g();
  } catch (...) {
    return 1;
  }
  return 0;
}

// IFUNC: cir.call exception @g(
// IFUNC: cir.func {{.*}}@g(){{.*}}alias(@resolve)
// IFUNC-NOT: #cir.nothrow
// IFUNC-SAME: cir.ifunc
