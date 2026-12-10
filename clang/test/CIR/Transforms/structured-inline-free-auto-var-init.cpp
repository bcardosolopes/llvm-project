// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -O2 \
// RUN:   -fclangir -ftrivial-auto-var-init=zero -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   threshold=12})' -o - | FileCheck %s --check-prefix=OFF
// RUN: cir-opt %t.cir -cir-inline-free-auto-var-init \
// RUN:   --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg), \
// RUN:   cir-structured-inline{policy=slot-a threshold=12})' -o - \
// RUN:   | FileCheck %s --check-prefix=ON
//
// A fill that the local's escape keeps is still counted: one unit more than
// `escapes` needs would inline it.
// RUN: cir-opt %t.cir -cir-inline-free-auto-var-init \
// RUN:   --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg), \
// RUN:   cir-structured-inline{policy=slot-a threshold=12})' -o - \
// RUN:   | FileCheck %s --check-prefix=ESCAPES
//
// With -ftrivial-auto-var-init=zero, CIRGen fills a record local with a
// memset. LLVM's SROA removes the memset of a local that only loads and
// stores use before LLVM sizes the callee. With
// -cir-inline-free-auto-var-init, the slot (a) inliner does not count such a
// fill in the size of the callee either.

struct P {
  int a;
  int b;
};
int sum(int x, int y) {
  P p;
  p.a = x;
  p.b = y;
  return (p.a * p.b + p.a - p.b) ^ (p.a + 3);
}

// OFF-LABEL: cir.func{{.*}} @_Z6callerii(
// OFF:         cir.call @_Z3sumii(
// ON-LABEL: cir.func{{.*}} @_Z6callerii(
// ON-NOT:      cir.call @_Z3sumii(
// ON:          cir.return
int caller(int x, int y) { return sum(x, y) + sum(y, x); }

struct Q {
  int a;
  int b;
};
void take(Q *);
int escapes(int x) {
  Q q;
  q.a = x;
  take(&q);
  return (q.b * x + q.a - x) ^ (q.b + 3);
}

// ESCAPES-LABEL: cir.func{{.*}} @_Z7caller2i(
// ESCAPES:         cir.call @_Z7escapesi(
int caller2(int x) { return escapes(x) + escapes(x + 1); }
