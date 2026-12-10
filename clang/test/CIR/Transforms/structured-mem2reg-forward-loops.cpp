// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   always-inline-cleanups=true},cir.func(cir-structured-mem2reg{ \
// RUN:   forward-members=true}))' -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,MEMBERS,PART
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   always-inline-cleanups=true},cir.func(cir-structured-mem2reg{ \
// RUN:   forward-members=true forward-copies=true}))' -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,COPIES,PART
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   always-inline-cleanups=true},cir.func(cir-structured-mem2reg{ \
// RUN:   forward-members=true forward-copies=true \
// RUN:   forward-copies-whole=true}))' -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,WHOLE

// The forwarding options against a read that a loop runs again after a
// write, and against a read in a cleanup that runs after its scope's body.
// `forward-members` and `forward-copies` read the local: a write of it
// anywhere in the loop keeps the local. `forward-copies` reads the source
// where the copy runs, so a later write of the source does not matter.
// `forward-copies-whole` reads the source where the read runs, so a write of
// the source anywhere in the loop, or in the scope body before its cleanup,
// keeps the local.

struct T {
  int a, b;
  long c;
};
void f(T) noexcept;
void g(int) noexcept;
bool next(int &);

// The local is written after the read in each iteration: the read stays.
// CHECK-LABEL: cir.func {{.*}}@_Z7membersi(
// CHECK: cir.do {
// CHECK: %[[A:.*]] = cir.get_member %{{.*}}[0] {name = "a"}
// CHECK-NEXT: %[[V:.*]] = cir.load {{.*}}%[[A]]
// CHECK-NEXT: cir.call @_Z1gi(%[[V]])
void members(int n) {
  T l{1, 2, 3};
  do {
    g(l.a);
    l.a = 3;
  } while (next(n));
}

// The source is written after the read in each iteration. `forward-copies`
// loads the member where the copy runs, before the loop.
// CHECK-LABEL: cir.func {{.*}}@_Z6copiesP1Ti(
// MEMBERS: cir.copy
// COPIES-NOT: cir.copy %
// COPIES: %[[A:.*]] = cir.get_member %{{.*}}[0] {name = "a"}
// COPIES-NEXT: %[[V:.*]] = cir.load {{.*}}%[[A]]
// COPIES: cir.do {
// COPIES: cir.call @_Z1gi(%[[V]])
void copies(T *p, int n) {
  T l = *p;
  do {
    g(l.a);
    p->a = 3;
  } while (next(n));
}

// A whole read in a do-while's condition after the body wrote the source:
// the local stays.
// CHECK-LABEL: cir.func {{.*}}@_Z7doWhileP1Ti(
// CHECK: cir.copy %{{.*}} to %[[L:[0-9]+]]
// PART: cir.copy %[[L]] to %[[A:[0-9]+]]
// PART-NEXT: cir.load {{.*}}%[[A]] : !cir.ptr<!rec_T>, !rec_T
// WHOLE: cir.load {{.*}}%[[L]] : !cir.ptr<!rec_T>, !rec_T
void doWhile(T *p, int n) {
  T l = *p;
  do {
    p->a = 3;
  } while ((f(l), next(n)));
}

// A whole read in a while loop's body, with the source written after it.
// CHECK-LABEL: cir.func {{.*}}@_Z9whileLoopP1Ti(
// CHECK: cir.copy %{{.*}} to %[[L:[0-9]+]]
// PART: cir.copy %[[L]] to %[[A:[0-9]+]]
// PART-NEXT: cir.load {{.*}}%[[A]] : !cir.ptr<!rec_T>, !rec_T
// WHOLE: cir.load {{.*}}%[[L]] : !cir.ptr<!rec_T>, !rec_T
void whileLoop(T *p, int n) {
  T l = *p;
  while (next(n)) {
    f(l);
    p->a = 2;
  }
}

// A copy out into a global, with the source written later in the loop.
T global;
// CHECK-LABEL: cir.func {{.*}}@_Z7copyOutP1Ti(
// CHECK: cir.copy %{{.*}} to %[[L:[0-9]+]]
// CHECK: cir.copy %[[L]] to %{{.*}} :
void copyOut(T *p, int n) {
  T l = *p;
  do {
    global = l;
    p->a = 4;
  } while (next(n));
}

// A whole read in a cleanup (an inlined destructor) after the scope's body
// wrote the source: the local stays.
void may(int);
struct W {
  T t;
  __attribute__((always_inline)) ~W() { f(t); }
};
// CHECK-LABEL: cir.func {{.*}}@_Z7cleanupP1Ti(
// CHECK: %[[W:[0-9]+]] = cir.alloca !rec_W
// CHECK: cir.copy
// CHECK: cir.cleanup.scope {
// CHECK: } cleanup {
// CHECK: %[[T:[0-9]+]] = cir.get_member %[[W]][0] {name = "t"}
// PART-NEXT: cir.copy %[[T]] to
// WHOLE-NEXT: cir.load {{.*}}%[[T]] : !cir.ptr<!rec_T>, !rec_T
void cleanup(T *p, int k) {
  W w{*p};
  p->a = 8;
  may(k);
}
