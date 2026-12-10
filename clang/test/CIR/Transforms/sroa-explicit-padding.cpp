// RUN: %clang_cc1 -triple aarch64-none-linux-android26 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func(cir-sroa{refuse-unsplit-copies=false whole-copy-slices=false}))' \
// RUN:   -o - | FileCheck %s
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func(cir-sroa))' \
// RUN:   -o - | FileCheck %s
//
// The first cir-opt run turns the copy rules of cir-sroa off, so that `l`
// reaches the padded-record rule this file tests. With the rules on, the
// second run, the output is the same.

// ClangIR gives `R0` an explicit padding byte after `f2`. Without
// `-ftrivial-auto-var-init`, the constant that initializes `l` leaves that
// byte `#cir.undef`. A copy out of `l` member by member would copy the
// undefined byte, and LLVM drops the store of an undefined value, so the
// destination's byte 7 would keep its old contents. The slot stays whole and
// the copy out stays one copy.

struct R0 {
  unsigned f0 : 7;
  unsigned char f1[4];
  signed char f2[2];
};

// CHECK: !rec_R0 = !cir.record<struct "R0" padded {!u8i, !cir.array<!u8i x 4>, !cir.array<!s8i x 2>, !u8i}>
// CHECK: cir.global {{.*}} @__const.t1.l = #cir.const_record<{{.*}}#cir.undef : !u8i}> : !rec_R0
// CHECK-LABEL: @t1(
// CHECK: %[[L:.*]] = cir.alloca !rec_R0, !cir.ptr<!rec_R0>, ["l"
// CHECK: cir.copy %{{.*}} to %[[L]]
// CHECK: cir.copy %[[L]] to %{{.*}} : !cir.ptr<!rec_R0>
extern "C" unsigned t1(R0 *out, unsigned x) {
  R0 l = {};
  l.f1[1] = x;
  *out = l;
  return l.f2[0];
}
