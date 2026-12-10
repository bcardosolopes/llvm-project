// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -ftrivial-auto-var-init=zero \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a}, \
// RUN:   cir.func(cir-structured-mem2reg{forward-members=true}))' \
// RUN:   -o %t.members.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a}, \
// RUN:   cir.func(cir-structured-mem2reg{forward-members=true \
// RUN:   forward-copies=false}))' -o %t.off.cir
// RUN: diff %t.members.cir %t.off.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a}, \
// RUN:   cir.func(cir-structured-mem2reg{forward-members=true \
// RUN:   forward-copies=true}))' -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir %s --check-prefixes=CHECK,ON
// RUN: FileCheck --input-file=%t.off.cir %s --check-prefixes=CHECK,OFF

// `forward-copies` gives a member load of a record local the value a
// `cir.copy` into the local wrote, by loading that member from the copy's
// source right after the copy, and erases a local nothing reads after that.
// Its volatile and scope cases are in structured-mem2reg-forward-copies.cir.

long sink(long);
void mayThrow();

struct Duration {
  long rep;
};

// A temporary copied from a reference argument, as `std::chrono`'s
// `_Cd(__lhs).count()` makes: the argument is then only loaded.
// CHECK-LABEL: cir.func {{.*}}@_Z8durationRK8DurationS1_(
// OFF: cir.alloca !rec_Duration
// OFF: cir.copy
// OFF: cir.copy
// ON-NOT: cir.alloca !rec_Duration,
// ON-NOT: cir.copy
// ON: %[[A:.*]] = cir.get_member %{{.*}}[0] {name = "rep"}
// ON-NEXT: cir.load align(8) %[[A]]
// ON: %[[B:.*]] = cir.get_member %{{.*}}[0] {name = "rep"}
// ON-NEXT: cir.load align(8) %[[B]]
// ON: cir.binop(sub
long duration(const Duration &a, const Duration &b) {
  return Duration(a).rep - Duration(b).rep;
}

struct Ref {
  const long *p;
};

static long take(Ref r) { return *r.p; }

// A by-value record parameter of a callee slot (a) inlined, initialized from
// a reference argument.
// CHECK-LABEL: cir.func {{.*}}@_Z6callerRK3Ref(
// OFF: cir.copy
// ON-NOT: cir.copy
// ON: %[[P:.*]] = cir.get_member %{{.*}}[0] {name = "p"}
// ON-NEXT: cir.load deref align(8) %[[P]]
// ON: cir.return
long caller(const Ref &r) { return take(r); }

// The copy reads the source where it runs: a later write to the source does
// not change the value forwarded.
// CHECK-LABEL: cir.func {{.*}}@_Z8snapshotR8Durationl(
// ON: %[[M:.*]] = cir.get_member %{{.*}}[0] {name = "rep"}
// ON-NEXT: %[[V:.*]] = cir.load align(8) %[[M]]
// ON: cir.store align(8) %arg1, %{{.*}} : !s64i, !cir.ptr<!s64i>
// ON-NEXT: cir.call @_Z4sinkl(%[[V]])
long snapshot(Duration &d, long v) {
  Duration copy = d;
  d.rep = v;
  return sink(copy.rep);
}

struct Two {
  Duration a;
  Duration b;
};

// A copy whose source points into the local itself is not forwarded, and
// the local stays.
// CHECK-LABEL: cir.func {{.*}}@_Z8intoSelfl(
// CHECK: cir.copy
// CHECK: %[[V:.*]] = cir.load align(8)
// CHECK-NEXT: cir.call @_Z4sinkl(%[[V]])
long intoSelf(long v) {
  Two t;
  t.b.rep = v;
  t.a = t.b;
  return sink(t.a.rep);
}

// A load outside the copied bytes takes the earlier store, not the copy;
// nothing reads the local then, so it goes, copy and all.
// CHECK-LABEL: cir.func {{.*}}@_Z7outsideRK8Durationl(
// ON-NOT: cir.copy
// ON: cir.call @_Z4sinkl(%arg1)
long outside(const Duration &d, long v) {
  Two t;
  t.b.rep = v;
  t.a = d;
  return sink(t.b.rep);
}

// A case nested in another case's scope, as in Duff's device: `case 1`
// enters past the copy, so the load must not take the copy's source. The
// function's control flow is not the region structure's, so nothing in it is
// forwarded.
// CHECK-LABEL: cir.func {{.*}}@_Z8duffCopyRK8Durationi(
// CHECK: cir.copy
// CHECK: cir.case(equal, [#cir.int<1> : !s32i]) {
// CHECK-NEXT: %[[M:.*]] = cir.get_member %{{.*}}[0] {name = "rep"}
// CHECK-NEXT: cir.load align(8) %[[M]]
long duffCopy(const Duration &src, int k) {
  Duration d;
  d.rep = 0;
  long r = -1;
  switch (k) {
  case 0: {
    d = src;
  case 1:
    r = d.rep;
  }
  }
  return r;
}
