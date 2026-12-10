// RUN: %clang_cc1 -triple aarch64-unknown-linux-android29 -O2 -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir.func(cir-generic-canonicalize))' -o - | FileCheck %s
//
// After mem2reg, nothing uses the value of these loads. cir-generic-canonicalize
// keeps every one that classic keeps: sequentially consistent, acquire and
// relaxed atomic loads, and volatile reads of a scalar and of a bit-field.

int ag;
volatile int vg;
struct B {
  int b : 3;
};
volatile struct B vb;

// CHECK-LABEL: cir.func {{.*}}@seq_cst(
// CHECK:         cir.load {{.*}}atomic(seq_cst)
void seq_cst(int c) {
  if (c)
    (void)__atomic_load_n(&ag, __ATOMIC_SEQ_CST);
}

// CHECK-LABEL: cir.func {{.*}}@acquire(
// CHECK:         cir.load {{.*}}atomic(acquire)
void acquire(void) { (void)__atomic_load_n(&ag, __ATOMIC_ACQUIRE); }

// CHECK-LABEL: cir.func {{.*}}@relaxed(
// CHECK:         cir.load {{.*}}atomic(relaxed)
void relaxed(void) { (void)__atomic_load_n(&ag, __ATOMIC_RELAXED); }

// CHECK-LABEL: cir.func {{.*}}@volatile_scalar(
// CHECK:         cir.load volatile
void volatile_scalar(int c) {
  if (c)
    (void)vg;
}

// CHECK-LABEL: cir.func {{.*}}@volatile_bitfield(
// CHECK:         cir.get_bitfield {{.*}}is_volatile
void volatile_bitfield(void) { (void)vb.b; }
