// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -fclangir \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-cxxabi-lowering %s \
// RUN:   -o /dev/null 2> %t.a64.cir
// RUN: FileCheck --input-file=%t.a64.cir %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fclangir \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-cxxabi-lowering %s \
// RUN:   -o /dev/null 2> %t.x64.cir
// RUN: FileCheck --input-file=%t.x64.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir %s -o %t.a64.oz.cir
// RUN: cir-opt %t.a64.oz.cir -o /dev/null \
// RUN:   -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg))'
// RUN: %clang_cc1 -triple armv7a-linux-androideabi26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir %s -o %t.arm.oz.cir
// RUN: cir-opt %t.arm.oz.cir -o /dev/null \
// RUN:   -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg))'

// A call through a pointer to member function picks the callee from the
// virtual bit. cir-cxxabi-lowering builds the two choices as a `cir.ternary`,
// so the call can sit in a region that must keep one block, such as a loop
// condition, and the structured passes that run before flattening still
// verify.

struct R {
  bool (R::*pmf)();
  bool ready;
};

// CHECK-LABEL: cir.func {{.*}} @_Z4spinR1R(
// CHECK: cir.while {
// CHECK: cir.ternary(
// CHECK-NOT: cir.brcond
// CHECK: cir.condition(
void spin(R &x) {
  while (!(x.*(x.pmf))()) {
  }
}

// CHECK-LABEL: cir.func {{.*}} @_Z5countR1R(
// CHECK: cir.for : cond {
// CHECK: cir.ternary(
// CHECK-NOT: cir.brcond
// CHECK: cir.condition(
int count(R &x) {
  int n = 0;
  for (; x.ready && (x.*(x.pmf))(); ++n) {
  }
  return n;
}

// CHECK-LABEL: cir.func {{.*}} @_Z5retryR1R(
// CHECK: cir.do {
// CHECK: } while {
// CHECK: cir.ternary(
// CHECK-NOT: cir.brcond
// CHECK: cir.condition(
void retry(R &x) {
  do {
    x.ready = false;
  } while ((x.*(x.pmf))());
}
