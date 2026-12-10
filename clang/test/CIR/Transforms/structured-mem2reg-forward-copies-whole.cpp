// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -ftrivial-auto-var-init=zero \
// RUN:   -mllvm -cir-record-layout-facts -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a}, \
// RUN:   cir.func(cir-structured-mem2reg{forward-members=true \
// RUN:   forward-copies=true}))' -o %t.copies.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a}, \
// RUN:   cir.func(cir-structured-mem2reg{forward-members=true \
// RUN:   forward-copies=true forward-copies-whole=false}))' -o %t.off.cir
// RUN: diff %t.copies.cir %t.off.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a}, \
// RUN:   cir.func(cir-structured-mem2reg{forward-members=true \
// RUN:   forward-copies=true forward-copies-whole=true}))' -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir %s --check-prefixes=CHECK,ON
// RUN: FileCheck --input-file=%t.off.cir %s --check-prefixes=CHECK,OFF

// `forward-copies-whole`: a whole read of a record local that a `cir.copy`
// wrote, a record load or a copy out of it, reads the copy's source where the
// read runs, and the forwarding repeats until nothing changes.

typedef __SIZE_TYPE__ size_t;
struct Range {
  const char *b;
  const char *e;
  size_t size() const { return e - b; }
};
void sink(Range);
void touch();

// A by-value argument: `t` is copied from the reference, then copied again
// into the call's argument temporary and loaded whole. Both locals go, and
// the call takes a load of the reference's record.
// CHECK-LABEL: cir.func {{.*}}@_Z6passOnRK5Range(
// ON-NOT: cir.copy %
// ON: %[[V:.*]] = cir.load align(8) %{{.*}} : !cir.ptr<!rec_Range>, !rec_Range
// ON-NEXT: cir.call @_Z4sink5Range(%[[V]])
// OFF: cir.copy %{{.*}} to %[[T:[0-9]+]]
// OFF: cir.copy %[[T]] to %[[A:[0-9]+]]
// OFF: cir.load align(8) %[[A]] : !cir.ptr<!rec_Range>, !rec_Range
void passOn(const Range &r) {
  Range t = r;
  sink(t);
}

// A chain, as in folly's EstimateSpaceToReserveAll: the inlined callee's
// by-value parameter `value` is copied from the reference, and a temporary
// from `value`. The temporary's loads move onto `value`, then onto the
// reference.
// CHECK-LABEL: cir.func {{.*}}@_Z5chainRK5Range(
// ON-NOT: cir.copy %
// ON: cir.get_member %{{.*}}[1] {name = "e"}
// ON-NOT: cir.copy %
// ON: cir.return
// OFF: ["value", init]
// OFF: cir.copy
inline size_t estimate(Range value) { return Range(value).size(); }
size_t chain(const Range &r) { return estimate(r); }

// A copy out: `t` is copied into a global. The global gets a store of the
// reference's record, and `t` goes.
// CHECK-LABEL: cir.func {{.*}}@_Z7copyOutRK5Range(
// ON-NOT: cir.copy %
// ON: %[[G:.*]] = cir.get_global @out
// ON-NEXT: %[[V:.*]] = cir.load align(8) %{{.*}} : !cir.ptr<!rec_Range>, !rec_Range
// ON-NEXT: cir.store align(8) %[[V]], %[[G]] : !rec_Range, !cir.ptr<!rec_Range>
// OFF: cir.copy %{{.*}} to %[[T:[0-9]+]]
// OFF: cir.copy %[[T]] to
Range out;
void copyOut(const Range &r) {
  Range t = r;
  out = t;
}

// A store to the source between the copy and the read: the read keeps the
// local. CallConvLowering coerces a by-value record argument that is a load
// by loading again from the load's address at the call, so a load of the
// source there would see the store.
// CHECK-LABEL: cir.func {{.*}}@_Z13writeToSourceR5Range(
// CHECK: cir.copy %{{.*}} to %[[T:[0-9]+]]
// CHECK: cir.store
// ON: cir.load align(8) %[[T]] : !cir.ptr<!rec_Range>, !rec_Range
// OFF: cir.copy %[[T]] to
void writeToSource(Range &r) {
  Range t = r;
  r.b = nullptr;
  sink(t);
}

// A call between the copy and the read may write the source, and the call
// argument is read from the source at the call (see above): the local stays.
// CHECK-LABEL: cir.func {{.*}}@_Z10callBeforeRK5Range(
// CHECK: cir.copy %{{.*}} to %[[T:[0-9]+]]
// CHECK-NEXT: cir.call @_Z5touchv()
// ON-NEXT: cir.load align(8) %[[T]] : !cir.ptr<!rec_Range>, !rec_Range
// OFF-NEXT: cir.copy %[[T]] to
void callBefore(const Range &r) {
  Range t = r;
  touch();
  sink(t);
}

// More than 16 bytes: AArch64 passes it in memory, and CallConvLowering
// passes the address the argument was loaded from. A load of the source would
// hand the callee the caller's object, which the callee may write.
struct Big {
  long a, b, c;
};
void sinkBig(Big);
// CHECK-LABEL: cir.func {{.*}}@_Z3bigRK3Big(
// CHECK: cir.copy %{{.*}} to %[[T:[0-9]+]]
// CHECK-NEXT: cir.copy %[[T]] to %[[A:[0-9]+]]
// CHECK-NEXT: cir.load align(8) %[[A]] : !cir.ptr<!rec_Big>, !rec_Big
void big(const Big &x) {
  Big t = x;
  sinkBig(t);
}

// Padding between members: a whole store would not move the padding bytes a
// copy moves, so the copy out stays.
struct Padded {
  char c;
  int i;
};
Padded padOut;
// CHECK-LABEL: cir.func {{.*}}@_Z6paddedRK6Padded(
// CHECK: cir.copy %{{.*}} to %[[T:[0-9]+]]
// CHECK: cir.copy %[[T]] to
void padded(const Padded &p) {
  Padded t = p;
  padOut = t;
}

// Not trivial for the purposes of calls (a destructor): the Itanium ABI
// passes it by the address of a temporary, which CallConvLowering takes from
// the load, so the whole load stays.
struct Owned {
  long v;
  Owned(const Owned &) = default;
  ~Owned();
};
void sinkOwned(Owned);
// CHECK-LABEL: cir.func {{.*}}@_Z5ownedRK5Owned(
// CHECK: cir.copy %{{.*}} to %[[A:[0-9]+]]
// CHECK: cir.load align(8) %[[A]] : !cir.ptr<!rec_Owned>, !rec_Owned
void owned(const Owned &o) { sinkOwned(o); }

// A declared move constructor makes it not trivial for the purposes of calls
// although its copy is a `cir.copy` and it has no destructor to call: the
// record facts say it is passed in memory, and CallConvLowering would pass
// the address the argument was loaded from, the caller's object.
struct Movable {
  long v;
  Movable(const Movable &) = default;
  Movable(Movable &&);
};
void sinkMovable(Movable);
// CHECK-LABEL: cir.func {{.*}}@_Z7movableRK7Movable(
// CHECK: cir.copy %{{.*}} to %[[A:[0-9]+]]
// CHECK-NEXT: cir.load align(8) %[[A]] : !cir.ptr<!rec_Movable>, !rec_Movable
void movable(const Movable &m) { sinkMovable(m); }

// A record returned from the return slot: CallConvLowering finds the slot
// through the load that `cir.return` returns, and on a target that returns
// the record in memory (armv7) it rewrites the slot into the caller's
// buffer. The return keeps loading the slot.
// CHECK-LABEL: cir.func {{.*}}@_Z8returnedRK5Rangeb(
// CHECK: %[[S:[0-9]+]] = cir.alloca !rec_Range, {{.*}}["__retval", return_slot]
// CHECK: cir.copy %{{.*}} to %[[S]]
// CHECK-NEXT: %[[V:[0-9]+]] = cir.load %[[S]] : !cir.ptr<!rec_Range>, !rec_Range
// CHECK-NEXT: cir.return %[[V]]
Range returned(const Range &r, bool b) {
  if (b)
    return r;
  return Range{};
}

// A case nested in another case's scope, as in Duff's device: the function
// is skipped.
// CHECK-LABEL: cir.func {{.*}}@_Z4duffRK5Rangei(
// CHECK: cir.copy %{{.*}} to %[[T:[0-9]+]]
// CHECK: cir.case(equal, [#cir.int<1> : !s32i]) {
// CHECK: cir.copy %[[T]] to
void duff(const Range &r, int k) {
  Range t{};
  switch (k) {
  case 0: {
    t = r;
  case 1:
    sink(t);
  }
  }
}
