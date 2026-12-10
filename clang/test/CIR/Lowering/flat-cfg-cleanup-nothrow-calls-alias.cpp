// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fexceptions -fcxx-exceptions -O0 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fexceptions -fcxx-exceptions -O0 -emit-llvm -mllvm -cir-lower-flat-cfg-cleanup-nothrow-calls %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fexceptions -fcxx-exceptions -O2 -disable-llvm-passes -emit-llvm -mllvm -cir-lower-flat-cfg-cleanup-nothrow-calls %s -o - | FileCheck %s

// A constructor's C1 is an alias of its C2. The alias's extra attributes may
// carry nothrow, but an alias lowers without attributes and promises nothing
// about the code it names: here C2 calls a function that may throw, so the
// call of C1 in the try region stays an invoke with its handler, with
// -cir-lower-flat-cfg-cleanup-nothrow-calls as without it.

int puts(const char *);
void may_throw();
struct S {
  S();
  int x;
};
S::S() {
  may_throw();
  x = 1;
}

// CHECK-LABEL: define {{.*}} @_Z1fv()
// CHECK: invoke void @_ZN1SC1Ev(
// CHECK: landingpad
// CHECK: catch ptr null
int f() {
  try {
    S s;
    return s.x;
  } catch (...) {
    puts("caught");
    return 7;
  }
}
