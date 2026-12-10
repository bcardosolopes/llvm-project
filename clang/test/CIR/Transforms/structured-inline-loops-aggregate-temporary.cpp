// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -O2 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=loops threshold=1000' \
// RUN:   -o - | FileCheck %s
//
// The loop inliner, which `cir-loop-opt` also uses, keeps the record
// temporary between `make` and `take` in the inlined body, as policy
// `slot-a` does (structured-inline-slot-a-aggregate-temporary.cpp):
// forwarding the stored value would pass the record from one call to the
// next as a value, and the conversion then writes `make`'s result into
// `take`'s argument temporary before that temporary's lifetime starts.

struct Big {
  long a, b, c;
};

Big make(int);
__attribute__((noinline)) long take(Big b) { return b.a + b.b + b.c; }

long fwd(int x) { return take(make(x)); }

// CHECK-LABEL: cir.func {{.*}} @_Z3runi(
// CHECK: cir.for
// CHECK-NOT: cir.call @_Z3fwdi
// CHECK: %[[TMP:.*]] = cir.alloca !rec_Big, !cir.ptr<!rec_Big>, ["agg.tmp0"]
// CHECK: %[[R:.*]] = cir.call @_Z4makei(
// CHECK-NEXT: cir.store {{.*}}%[[R]], %[[TMP]] : !rec_Big
// CHECK-NEXT: %[[V:.*]] = cir.load {{.*}}%[[TMP]]
// CHECK-NEXT: cir.call @_Z4take3Big(%[[V]])
long run(int n) {
  long s = 0;
  for (int i = 0; i < n; ++i)
    s += fwd(i);
  return s;
}

__attribute__((noinline)) Big make(int x) { return Big{x, 2L * x, 3L * x}; }
