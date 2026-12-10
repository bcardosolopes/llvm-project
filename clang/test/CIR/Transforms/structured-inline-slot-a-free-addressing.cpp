// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a \
// RUN:   minsize-threshold=2 free-addressing=true remarks=true' \
// RUN:   -o %t.out.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.out.cir %s
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a \
// RUN:   minsize-threshold=2 free-addressing=false dead-callee=false' -o - \
// RUN:   | FileCheck %s --check-prefix=OFF
//
// Policy `slot-a` counts address arithmetic that folds into the access using
// it as free in a callee's weighted size, as LLVM's inline cost does: member
// and element addresses with constant indices, non-null base-class addresses,
// and casts that change no bits. `get` loads through two member addresses
// and an element address, so it weighs 1 and fits a `minsize` caller at
// `minsize-threshold=2`; counted, it weighs 4 and does not. The OFF run also
// turns off `dead-callee`, which would take `get` too.

struct Inner {
  int a;
  int b[4];
};
struct Outer {
  long pad;
  Inner in;
};

static int get(Outer *o) { return o->in.b[2]; }

// REMARK: remark: [CIR-PASS:cir-structured-inline] inlined _ZL3getP5Outer (size)
// REMARK: remark: [CIR-PASS:cir-structured-inline] inlined _ZL3getP5Outer (size)
// CHECK-LABEL: cir.func {{.*}} @_Z3twoP5OuterS0_(
// CHECK-NOT: cir.call @_ZL3getP5Outer
// CHECK: cir.return
// OFF-LABEL: cir.func {{.*}} @_Z3twoP5OuterS0_(
// OFF: cir.call @_ZL3getP5Outer
// OFF: cir.call @_ZL3getP5Outer
__attribute__((minsize)) int two(Outer *o, Outer *p) {
  return get(o) + get(p);
}
