// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -target-feature +neon \
// RUN:   -std=c++20 -O2 -fclangir -ftrivial-auto-var-init=zero -emit-cir %s \
// RUN:   -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a})' \
// RUN:   -o - | FileCheck %s --check-prefix=OFF
// RUN: cir-opt %t.cir -cir-inline-forward-auto-var-init \
// RUN:   --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg), \
// RUN:   cir-structured-inline{policy=slot-a})' -o - \
// RUN:   | FileCheck %s --check-prefix=ON
//
// With -ftrivial-auto-var-init=zero, the NEON intrinsics of arm_neon.h fill
// their result local `__ret` before they write it. The slot (a) inliner
// forwards a local of an inlined body that one store writes before every
// load, and the fill is a second store. With
// -cir-inline-forward-auto-var-init, the inliner reads the fill as the
// initial value of the local, which no load reads, and forwards the local.

#include <arm_neon.h>

// OFF-LABEL: cir.func{{.*}} @_Z3add13__Float32x4_tS_(
// OFF:         cir.alloca !cir.vector<4 x !cir.float>, {{.*}} ["__ret"
// ON-LABEL: cir.func{{.*}} @_Z3add13__Float32x4_tS_(
// ON-NOT:      ["__ret"
// ON:          cir.return
float32x4_t add(float32x4_t x, float32x4_t y) { return vaddq_f32(x, y); }

// A local that a load reads between the fill and the store keeps its slot:
// that load reads the fill.
// ON-LABEL: cir.func{{.*}} @_Z12readsTheFillP13__Float32x4_t(
// ON:         cir.alloca !cir.vector<4 x !cir.float>, {{.*}} ["v"
static inline __attribute__((always_inline)) float32x4_t
readsFill(float32x4_t *out) {
  float32x4_t v;
  *out = v;
  v = (float32x4_t){1, 2, 3, 4};
  return v;
}
float32x4_t readsTheFill(float32x4_t *out) { return readsFill(out); }
