// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg))' -o %t.default.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg{forward-members=false}))' -o %t.off.cir
// RUN: diff %t.default.cir %t.off.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg{forward-members=true}))' -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir %s --check-prefixes=CHECK,ON
// RUN: FileCheck --input-file=%t.off.cir %s --check-prefixes=CHECK,OFF
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz \
// RUN:   -flto=full -fcxx-exceptions -fexceptions -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=CLASSIC
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -ftrivial-auto-var-init=zero \
// RUN:   -emit-cir %s -o %t.zero.cir
// RUN: cir-opt %t.zero.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg{forward-members=true}))' -o - \
// RUN:   | FileCheck %s --check-prefix=ZERO

// `forward-members` replaces a scalar load of a member of a record local
// whose address does not escape with the value of the last store to that
// member, when the store runs before the load on every path and nothing
// between them writes the member.

long sink(long);
void use(void *);
void mayThrow();

struct Pair {
  long a;
  long b;
};

// The store to `p.a` reaches the load past a call: the local's address does
// not escape, so the call cannot write it.
// CHECK-LABEL: cir.func {{.*}}@_Z8pastCalll(
// CHECK: cir.call @_Z8mayThrowv()
// OFF: %[[V:.*]] = cir.load align(8)
// OFF: cir.call @_Z4sinkl(%[[V]])
// ON-NOT: cir.load
// ON: cir.call @_Z4sinkl(%arg0)
long pastCall(long x) {
  Pair p;
  p.a = x;
  p.b = 2;
  mayThrow();
  return sink(p.a);
}

// The store sits in a nested scope; its value leaves the scope as a result.
// CHECK-LABEL: cir.func {{.*}}@_Z9fromScopel(
// ON: %[[R:.*]] = cir.scope {
// ON: %[[T:.*]] = cir.call @_Z4sinkl(%arg0)
// ON: cir.yield %[[T]] : !s64i
// ON-NEXT: } : !s64i
// ON-NOT: cir.load
// ON: cir.call @_Z4sinkl(%[[R]])
// OFF: %[[V:.*]] = cir.load align(8)
// OFF: cir.call @_Z4sinkl(%[[V]])
long fromScope(long x) {
  Pair p;
  {
    long t = sink(x);
    p.a = t;
  }
  return sink(p.a);
}

// A copy into the local between the store and the load writes `p.a`.
// CHECK-LABEL: cir.func {{.*}}@_Z6copiedlP4Pair(
// CHECK: cir.copy
// CHECK: %[[V:.*]] = cir.load align(8) %{{.*}} : !cir.ptr<!s64i>, !s64i
// CHECK: cir.call @_Z4sinkl(%[[V]])
long copied(long x, Pair *q) {
  Pair p;
  p.a = x;
  p = *q;
  return sink(p.a);
}

// A store under a condition between them: no join.
// CHECK-LABEL: cir.func {{.*}}@_Z11conditionallb(
// CHECK: cir.if
// CHECK: %[[V:.*]] = cir.load align(8) %{{.*}} : !cir.ptr<!s64i>, !s64i
// CHECK: cir.call @_Z4sinkl(%[[V]])
long conditional(long x, bool c) {
  Pair p;
  p.a = x;
  if (c)
    p.a = 7;
  return sink(p.a);
}

// A store to the other member does not stop it.
// CHECK-LABEL: cir.func {{.*}}@_Z11otherMemberl(
// OFF: cir.load align(8)
// ON-NOT: cir.load
// ON: cir.call @_Z4sinkl(%arg0)
long otherMember(long x) {
  Pair p;
  p.a = x;
  p.b = 5;
  return sink(p.a);
}

// The address escapes: nothing is forwarded.
// CHECK-LABEL: cir.func {{.*}}@_Z7escapesl(
// CHECK: cir.call @_Z3usePv(
// CHECK: %[[V:.*]] = cir.load align(8) %{{.*}} : !cir.ptr<!s64i>, !s64i
// CHECK: cir.call @_Z4sinkl(%[[V]])
long escapes(long x) {
  Pair p;
  p.a = x;
  use(&p);
  return sink(p.a);
}

// A loop that writes the member: the store before it does not reach.
// CHECK-LABEL: cir.func {{.*}}@_Z4loopli(
// CHECK: cir.for
// CHECK: %[[V:.*]] = cir.load align(8) %{{.*}} : !cir.ptr<!s64i>, !s64i
// CHECK: cir.call @_Z4sinkl(%[[V]])
long loop(long x, int n) {
  Pair p;
  p.a = x;
  for (int i = 0; i < n; ++i) {
    sink(p.a);
    p.a = i;
  }
  return 0;
}

union Pun {
  long l;
  double d;
};

// Another member of a union shares the bytes: no type pun.
// CHECK-LABEL: cir.func {{.*}}@_Z3punl(
// CHECK: cir.load align(8) %{{.*}} : !cir.ptr<!cir.double>, !cir.double
double pun(long x) {
  Pun u;
  u.l = x;
  return u.d;
}

// A volatile load is left alone.
// CHECK-LABEL: cir.func {{.*}}@_Z12volatileLoadl(
// CHECK: cir.load volatile
long volatileLoad(long x) {
  Pair p;
  p.a = x;
  return *(volatile long *)&p.a;
}

struct Holder {
  long *ptr;
  bool constructed;
  ~Holder();
};

// libc++'s __construct_node shape: a named return value with a destructor,
// whose cleanup on unwind and destructor under the return flag take its
// address. Neither runs on a path that reaches the loads.
// CHECK-LABEL: cir.func {{.*}}@_Z9constructl(
// CHECK: cir.call exception @_Znwm(
// CHECK: cleanup {
// CHECK-NEXT: cir.call @_ZN6HolderD1Ev(%0)
// OFF: cir.load deref align(8) %{{.*}} : !cir.ptr<!cir.ptr<!s64i>>,
// ON-NOT: cir.load {{.*}} : !cir.ptr<!cir.ptr<!s64i>>,
// CHECK: cir.if
// CHECK-NEXT: cir.call @_ZN6HolderD1Ev(%0)
// With -ftrivial-auto-var-init=zero, CIRGen sets the named return value to
// zero through a bitcast and a `cir.libc.memset`: a write, not an escape.
// ZERO-LABEL: cir.func {{.*}}@_Z9constructl(
// ZERO: cir.libc.memset {{.*}} {cir.auto_init
// ZERO-NOT: cir.load {{.*}} : !cir.ptr<!cir.ptr<!s64i>>,
// ZERO: cir.return
Holder construct(long v) {
  Holder h;
  h.ptr = new long(v);
  h.constructed = false;
  mayThrow();
  *h.ptr += 1;
  h.constructed = true;
  sink(*h.ptr);
  return h;
}

// The memset is the last write before the load: nothing is forwarded.
// ZERO-LABEL: cir.func {{.*}}@_Z9zeroFirstl(
// ZERO: cir.libc.memset {{.*}} {cir.auto_init
// ZERO: cir.load {{.*}} : !cir.ptr<!cir.ptr<!s64i>>, !cir.ptr<!s64i>
// ZERO: cir.return
Holder zeroFirst(long v) {
  Holder h;
  sink((long)h.ptr);
  h.ptr = new long(v);
  return h;
}

// A named return value inside a `cir.try` whose handler can return to
// the normal path (here it rethrows, which does not end in `cir.resume`):
// its destructor in the cleanup of `mayThrow` does not count as unwind-only,
// so it takes the local's address and nothing is forwarded.
// CHECK-LABEL: cir.func {{.*}}@_Z8rethrownl(
// CHECK: cir.call exception @_Z8mayThrowv() {{.*}}cleanup {
// CHECK-NEXT: cir.call @_ZN6HolderD1Ev(%0)
// CHECK: cir.load align(8) %{{.*}} : !cir.ptr<!cir.ptr<!s64i>>,
// CHECK: } catch all {
Holder rethrown(long x) {
  try {
    Holder h;
    h.ptr = (long *)x;
    mayThrow();
    sink((long)h.ptr);
    return h;
  } catch (...) {
    throw;
  }
}

struct Big {
  long a;
  long b;
  long c;
};

// The return slot is assumed not to alias the callee's other arguments,
// as classic's `sret noalias` makes LLVM assume: `T t = f(t);` passes `t`
// both ways. Both forward 1 to `sink`.
// CHECK-LABEL: cir.func {{.*}}@_Z8aliasingR3Big(
// CHECK: cir.alloca !rec_Big, {{.*}}["__retval", return_slot]
// ON: %[[ONE:.*]] = cir.const #cir.int<1> : !s64i
// ON-NOT: cir.load align(8)
// ON: cir.call @_Z4sinkl(%[[ONE]])
// OFF: %[[V:.*]] = cir.load align(8)
// OFF: cir.call @_Z4sinkl(%[[V]])
// CLASSIC-LABEL: define {{.*}}@_Z8aliasingR3Big(
// CLASSIC-SAME: noalias {{.*}}sret(%struct.Big)
// CLASSIC: store i64 2, ptr %r
// CLASSIC: call noundef i64 @_Z4sinkl(i64 noundef 1)
Big aliasing(Big &r) {
  Big x;
  x.a = 1;
  r.a = 2;
  sink(x.a);
  return x;
}

void initFromSelf() {
  Big t = aliasing(t);
  use(&t);
}
