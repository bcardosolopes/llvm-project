// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -O2 \
// RUN:   -fclangir -ftrivial-auto-var-init=zero -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir \
// RUN:   --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg))' \
// RUN:   -o - | FileCheck %s --check-prefix=OFF
// RUN: cir-opt %t.cir -cir-structured-mem2reg-auto-var-init \
// RUN:   --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg))' \
// RUN:   -o - | FileCheck %s --check-prefix=ON
//
// The pattern fill is not a zero, so the local keeps its slot.
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -O2 \
// RUN:   -fclangir -ftrivial-auto-var-init=pattern -emit-cir %s -o %t.p.cir
// RUN: cir-opt %t.p.cir -cir-structured-mem2reg-auto-var-init \
// RUN:   --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg))' \
// RUN:   -o - | FileCheck %s --check-prefix=OFF
//
// Without the ABI type rule, records are candidates too, but a record keeps
// its memset, which also zeroes its padding: when its address escapes, and
// when it is promoted and its value reaches memory through a store that
// writes only its members.
// RUN: cir-opt %t.cir -cir-structured-mem2reg-auto-var-init \
// RUN:   --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg{ \
// RUN:   abi-safe-types=false}))' -o - | FileCheck %s --check-prefix=RECORD
//
// With -ftrivial-auto-var-init=zero, CIRGen fills a bool local with a
// memset through a bitcast, and structured mem2reg leaves a local with such
// a use in memory. With -cir-structured-mem2reg-auto-var-init, the pass
// first replaces a zero fill of a local it may promote by a store of the
// zero value, and promotes the local.

// OFF-LABEL: cir.func{{.*}} @_Z4flagi(
// OFF:         cir.alloca !cir.bool, !cir.ptr<!cir.bool>, ["b"
// ON-LABEL: cir.func{{.*}} @_Z4flagi(
// ON-NOT:      ["b"
// ON:          cir.return
bool flag(int n) {
  bool b;
  if (n > 3)
    b = true;
  else
    b = false;
  return b;
}

struct P {
  char c;
  int i;
};
void use(void *);

// RECORD-LABEL: cir.func{{.*}} @_Z3escv(
// RECORD:         %[[P:.*]] = cir.alloca !rec_P, !cir.ptr<!rec_P>, ["p"
// RECORD:         %[[V:.*]] = cir.cast bitcast %[[P]]
// RECORD:         cir.libc.memset {{.*}} bytes from %[[V]] {{.*}}cir.auto_init
// RECORD-NOT:     cir.store {{.*}}%[[P]] {cir.auto_init}
// RECORD:         cir.return
void esc() {
  P p;
  use(&p);
}

// RECORD-LABEL: cir.func{{.*}} @_Z8copyOut4P1PS0_i(
// RECORD:         cir.libc.memset {{.*}}cir.auto_init
// RECORD:         cir.return
void copyOut4(P *out, P *in, int k) {
  P p;
  if (k > 3)
    p = *in;
  *out = p;
}
