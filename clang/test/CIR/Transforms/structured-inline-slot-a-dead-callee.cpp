// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a remarks=true \
// RUN:   single-use=hidden dead-callee=true minsize-threshold=2' \
// RUN:   -o %t.out.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.out.cir %s
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a remarks=true \
// RUN:   single-use=hidden nested-returns=always-inline minsize-threshold=2' \
// RUN:   -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OFF --allow-empty
//
// Two rules of policy `slot-a` beyond the size and always_inline rules: a
// callee with one use is inlined even when it returns from a nested region
// (`nested-returns=only-use`), and a callee whose uses are all direct calls
// is inlined at every call when the inlined copies weigh no more than the
// callee and its calls (`dead-callee`): n * (size - 3) <= size.

int ext(int);

// One use, and a return inside an `if`.
static int clamp(int x) {
  if (x < 0)
    return ext(0);
  return ext(x) + ext(x + 1) + ext(x + 2);
}

// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _ZL5clampi (only use)
// OFF-NOT: inlined _ZL5clampi
// CHECK-LABEL: cir.func {{.*}} @_Z8useClampi(
// CHECK-NOT: cir.call @_ZL5clampi
// CHECK: cir.return
int useClamp(int x) { return clamp(x); }

// Weighted size 5, two calls: 2 * (5 - 3) <= 5.
static int twice(int x) { return ext(x) * 2 + 1; }

// REMARK-DAG: remark: [CIR-PASS:cir-structured-inline] inlined _ZL5twicei (dead callee)
// OFF-NOT: inlined _ZL5twicei
// CHECK-LABEL: cir.func {{.*}} @_Z8useTwicei(
// CHECK-NOT: cir.call @_ZL5twicei
// CHECK: cir.return
__attribute__((minsize)) int useTwice(int x) {
  return twice(x) + twice(x + 1);
}

// Weighted size 11, two calls: 2 * (11 - 3) > 11.
static int big(int x) { return ext(x) * 2 + ext(x + 1) * 3 + 1; }

// REMARK-NOT: inlined _ZL3bigi
// CHECK-LABEL: cir.func {{.*}} @_Z6useBigi(
// CHECK: cir.call @_ZL3bigi
// CHECK: cir.call @_ZL3bigi
__attribute__((minsize)) int useBig(int x) { return big(x) + big(x + 1); }

// Its address is taken, so inlining its calls does not delete it.
static int taken(int x) { return ext(x) * 2 + 1; }
int (*takenAddress)(int) = taken;

// REMARK-NOT: inlined _ZL5takeni
// CHECK-LABEL: cir.func {{.*}} @_Z8useTakeni(
// CHECK: cir.call @_ZL5takeni
// CHECK: cir.call @_ZL5takeni
__attribute__((minsize)) int useTaken(int x) {
  return taken(x) + taken(x + 1);
}
