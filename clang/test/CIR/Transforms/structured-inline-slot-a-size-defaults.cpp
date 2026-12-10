// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fvisibility-inlines-hidden -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a remarks=true' \
// RUN:   -o %t.out.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.out.cir %s
//
// Policy `slot-a` inlines whatever its size only what LLVM's inliner gives
// its last-call bonus: a local callee with one use. A hidden linkonce_odr
// callee with one use in the unit stays a call, since other units call it
// too and the linker keeps one copy for all of them. Under `minsize` a local
// callee with several uses is inlined only when it is about as small as the
// call it replaces (`minsize-threshold`), as LLVM's inliner does.

int ext(int);

inline int big(int x) {
  return ext(x) * 3 + ext(x + 1) * 5 + ext(x + 2) * 7 + ext(x + 3);
}

static int bigStatic(int x) {
  return ext(x) * 3 + ext(x + 1) * 5 + ext(x + 2) * 7 + ext(x + 3);
}

static int small(int x) { return ext(x + 1); }

static int medium(int x) { return ext(x) + ext(x + 1) + ext(x + 2); }

// REMARK-NOT: inlined _Z3bigi
// REMARK: inlined _ZL9bigStatici (only use)
// REMARK-NOT: inlined _Z3bigi
// REMARK-NOT: inlined _ZL6mediumi
// CHECK-LABEL: cir.func {{.*}} @_Z3usei(
// CHECK: cir.call @_Z3bigi(
// CHECK-NOT: cir.call @_ZL9bigStatici(
// CHECK: cir.return
__attribute__((minsize)) int use(int x) {
  return big(x) + bigStatic(x) + small(x) + small(x + 1) + small(x + 2) +
         medium(x) + medium(x + 1) + medium(x + 2);
}
