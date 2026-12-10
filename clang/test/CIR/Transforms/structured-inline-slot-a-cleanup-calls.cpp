// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a})' \
// RUN:   -o - | FileCheck %s --check-prefixes=CHECK,OFF
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   cleanup-calls=true})' -o - | FileCheck %s --check-prefixes=CHECK,ON
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi26 -std=c++20 -O1 \
// RUN:   -fclangir -fcxx-exceptions -fexceptions -emit-cir %s -o %t.arm.cir
// RUN: cir-opt %t.arm.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a})' \
// RUN:   -o - | FileCheck %s --check-prefixes=CHECK,OFF
// RUN: cir-opt %t.arm.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   cleanup-calls=true})' -o - | FileCheck %s --check-prefixes=CHECK,ON

// A destructor called in a cleanup stays a call, since FlattenCFG copies a
// cleanup to each of its exits. With `cleanup-calls`, a destructor whose
// body is straight-line code that cannot unwind is inlined there. Under the
// ARM C++ ABI a destructor returns `this`, which the call in the cleanup
// leaves unused.

struct Tx {
  int *&end;
  int *pos;
  Tx(int *&e) : end(e), pos(e) {}
  ~Tx() { end = pos; }
};

// A branch holds a region: it stays a call.
struct Branchy {
  int *&end;
  int *pos;
  Branchy(int *&e) : end(e), pos(e) {}
  ~Branchy() {
    if (pos)
      end = pos;
  }
};

void mayThrow(int *);

// A destructor that may throw stays a call.
struct Throwing {
  int *pos;
  ~Throwing() noexcept(false) { mayThrow(pos); }
};

void construct(int *&end) {
  Tx tx(end);
  mayThrow(tx.pos);
  ++tx.pos;
}

// CHECK-LABEL: cir.func {{.*}}@_Z9constructRPi(
// CHECK:         } cleanup {
// OFF-NEXT:        cir.call @_ZN2TxD1Ev(
// ON-NOT:          cir.call
// ON:              cir.store
// ON-NEXT:         cir.yield

void branchy(int *&end) {
  Branchy b(end);
  mayThrow(b.pos);
}

// CHECK-LABEL: cir.func {{.*}}@_Z7branchyRPi(
// CHECK:         } cleanup {
// CHECK-NEXT:      cir.call @_ZN7BranchyD1Ev(

void throwing(int *p) {
  Throwing t{p};
  mayThrow(p);
}

// CHECK-LABEL: cir.func {{.*}}@_Z8throwingPi(
// CHECK:         } cleanup {
// CHECK-NEXT:      cir.call @_ZN8ThrowingD1Ev(

// A call that cannot unwind is straight-line code too: its empty cleanup
// region is no region of code.
void release(int *) noexcept;
struct Releasing {
  int *pos;
  ~Releasing() { release(pos); }
};

void releasing(int *p) {
  Releasing r{p};
  mayThrow(p);
}

// CHECK-LABEL: cir.func {{.*}}@_Z9releasingPi(
// CHECK:         cleanup {
// OFF-NEXT:        cir.call @_ZN9ReleasingD1Ev(
// ON-NOT:          cir.call @_ZN9ReleasingD
// ON:              cir.call @_Z7releasePi(
// ON-NEXT:         cir.yield
