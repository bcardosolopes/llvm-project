// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -c %s -o %t.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: cir-opt %t.cir | FileCheck %s
// RUN: %clang -target aarch64-none-linux-android21 -fclangir -O2 -S \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=TEXT

// A fat object's `cir.record_abi` names the records of its function
// signatures that a call does not pass as a value. When every record passes
// as a value, as every C record does, the table is empty rather than absent:
// absent means nothing is known, and passes that read the table, like the
// slot-a inliner, then refuse every record argument and result.

// CHECK: cir.record_abi = {}
// CHECK: cir.func{{.*}}@sum

// The text path still writes no table.
// TEXT-NOT: cir.record_abi

struct P {
  int x, y;
};

int sum(struct P p) { return p.x + p.y; }
