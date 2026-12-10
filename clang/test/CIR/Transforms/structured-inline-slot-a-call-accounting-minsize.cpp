// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Os -fclangir \
// RUN:   -emit-cir %s -o %t.os.cir
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir %s -o %t.oz.cir
// RUN: cir-opt %t.os.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a})' \
// RUN:   -o - | FileCheck %s --check-prefixes=CHECK,KEPT
// RUN: cir-opt %t.os.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   call-accounting=llvm})' -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,INLINED
// RUN: cir-opt %t.os.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   call-accounting=llvm-minsize})' -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,KEPT
// RUN: cir-opt %t.oz.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   call-accounting=llvm-minsize})' -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,INLINED

// `call-accounting=llvm-minsize` weighs calls as LLVM does for `minsize`
// callers (all of them at -Oz) and keeps the flat rule for the others: at
// -Os, where callers are `optsize`, it does what `flat` does.

struct Box {
  int a, b, c, d, e, f, g;
};

// Seven stores and no call: over the `optsize` threshold of 6 with flat
// accounting, inside it once LLVM's accounting credits the call.
inline void fill(Box *box, int x, int y) {
  box->a = x;
  box->b = y;
  box->c = x;
  box->d = y;
  box->e = x;
  box->f = y;
  box->g = x;
}

void leaf(Box *box, int x, int y) { fill(box, x, y); }

// CHECK-LABEL: cir.func {{.*}}@_Z4leafP3Boxii(
// KEPT:          cir.call @_Z4fillP3Boxii(
// INLINED-NOT:   cir.call
// INLINED:       cir.return
