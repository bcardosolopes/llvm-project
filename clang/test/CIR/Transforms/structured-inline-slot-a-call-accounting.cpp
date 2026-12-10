// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a})' \
// RUN:   -o - | FileCheck %s --check-prefixes=CHECK,FLAT
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   call-accounting=llvm})' -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,LLVM
// RUN: not cir-opt %t.cir --pass-pipeline='builtin.module( \
// RUN:   cir-structured-inline{policy=slot-a call-accounting=other})' \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=BAD

// With `call-accounting=llvm`, slot-a weighs calls as LLVM's inline cost
// does: a call in a callee weighs one per argument plus 6, the call that
// inlining removes is credited the same, and a `minsize` caller (all of
// them at -Oz) takes callees up to 1.

struct Box {
  int a, b, c, d, e;
  int depth;
  bool slow(int *p, int d);
};

// A leaf: five stores and no call. Flat accounting keeps it (weight 5, over
// the `minsize` threshold of 4); LLVM's accounting credits the call it
// removes, 3 for the arguments plus 6, and inlines it.
inline void fill(Box *box, int x, int y) {
  box->a = x;
  box->b = y;
  box->c = x;
  box->d = y;
  box->e = x;
}

// A wrapper: a load and a call. Flat accounting takes it (a call weighs 3);
// LLVM's accounting weighs the call as much as the call it would remove,
// so the load is left over and it stays a call.
inline bool done(Box *box, int *p) { return box->slow(p, box->depth); }

void leaf(Box *box, int x, int y) { fill(box, x, y); }

// CHECK-LABEL: cir.func {{.*}}@_Z4leafP3Boxii(
// FLAT:          cir.call @_Z4fillP3Boxii(
// LLVM-NOT:      cir.call
// LLVM:          cir.return

bool wrapper(Box *box, int *p) { return done(box, p); }

// CHECK-LABEL: cir.func {{.*}}@_Z7wrapperP3BoxPi(
// FLAT-NOT:      cir.call @_Z4doneP3BoxPi(
// FLAT:          cir.call @_ZN3Box4slowEPii(
// LLVM:          cir.call @_Z4doneP3BoxPi(

// BAD: call-accounting must be flat, llvm or llvm-minsize
