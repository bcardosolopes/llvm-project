// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a' -o - \
// RUN:   | FileCheck %s
//
// The inlined body puts the record `make` returns in a temporary, and passes
// the temporary's value to `take`. Both return and take the record through
// memory. The temporary stays: forwarding the stored value would pass the
// record from one call to the next as a value, and the conversion then
// writes `make`'s result into `take`'s argument temporary before that
// temporary's lifetime starts, so LLVM deletes the write.

struct Big {
  long a, b, c;
};

Big make(int);
void take(Big);

__attribute__((always_inline)) inline void fwd(int x) { take(make(x)); }

// CHECK-LABEL: cir.func {{.*}} @_Z3runi(
// CHECK-NOT: cir.call @_Z3fwdi
// CHECK: %[[TMP:.*]] = cir.alloca !rec_Big, !cir.ptr<!rec_Big>, ["agg.tmp0"]
// CHECK: %[[R:.*]] = cir.call @_Z4makei(
// CHECK-NEXT: cir.store {{.*}}%[[R]], %[[TMP]] : !rec_Big
// CHECK-NEXT: %[[V:.*]] = cir.load {{.*}}%[[TMP]]
// CHECK-NEXT: cir.call @_Z4take3Big(%[[V]])
void run(int x) { fwd(x); }
