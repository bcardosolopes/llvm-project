// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-cir -O1 %s -o %t.cir
// RUN: cir-opt %t.cir --verify-each -cir-flatten-cfg -o - | FileCheck %s
//
// FlattenCFG folds a branch on a constant that a block passes on, and
// removes the block if it only forwards. Here that block takes an argument,
// the value of the dead `&&`, which nothing uses: the argument goes, with
// the values its predecessors pass, and then the block goes. Before, the
// predecessors passed the values to a block that takes none.

unsigned h(unsigned);
void use(unsigned);

// CHECK-LABEL: cir.func{{.*}} @_Z1fjjb(
// CHECK-NOT:     ^bb{{[0-9]+}}(%{{.*}}: !cir.bool):
// CHECK:       ^{{bb[0-9]+}}:  // 3 preds:
// CHECK-NEXT:    cir.const #cir.int<1>
// CHECK-NEXT:    cir.call @_Z3usej(
void f(unsigned a, unsigned b, bool c) {
  if (c ? ((void)(h(a) > 20u && h(b) < 30u), true) : (a > 1u))
    use(1u);
}
