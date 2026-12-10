// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -Os -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   max-caller-size=60})' -o %t.off.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   max-caller-size=60 call-accounting=llvm-minsize})' -o %t.on.cir
// RUN: diff %t.off.cir %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir %s

// With `call-accounting=llvm-minsize`, a caller without `minsize` is sized
// as without the key, including the size it grows by as callees are
// inlined into it, so `max-caller-size` stops it at the same call.

__attribute__((noinline)) void sink(int, int, int, int, int, int, int, int);

static inline __attribute__((always_inline)) void helper(int x) {
  sink(x, 1, 2, 3, 4, 5, 6, 7);
  sink(x, 2, 2, 3, 4, 5, 6, 7);
  sink(x, 3, 2, 3, 4, 5, 6, 7);
  sink(x, 4, 2, 3, 4, 5, 6, 7);
}

int big(int k) {
  helper(k);
  helper(k + 1);
  helper(k + 2);
  helper(k + 3);
  helper(k + 4);
  helper(k + 5);
  return k;
}

// CHECK-LABEL: cir.func {{.*}}@_Z3bigi(
// CHECK-COUNT-2: cir.call @_ZL6helperi(
// CHECK-NOT:     cir.call @_ZL6helperi(
// CHECK:         cir.return
