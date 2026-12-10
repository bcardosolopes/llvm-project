// RUN: mlir-opt -llvm-legalize-for-export %s | FileCheck %s

// The blocks that take a repeated successor's second and later edges
// are created successor by successor, in the order of each successor's first
// edge, not in the order of a map keyed by block address, so the translated
// module does not depend on heap addresses.

// CHECK-LABEL: @order_of_first_edges
llvm.func @order_of_first_edges(%arg0: i32, %arg1: i32, %arg2: i32) {
  llvm.switch %arg0 : i32, ^bb7 [
    0: ^bb6(%arg1 : i32),
    1: ^bb3(%arg2 : i32),
    2: ^bb5(%arg1 : i32),
    3: ^bb1(%arg2 : i32),
    4: ^bb4(%arg1 : i32),
    5: ^bb2(%arg2 : i32),
    6: ^bb6(%arg1 : i32),
    7: ^bb3(%arg2 : i32),
    8: ^bb5(%arg1 : i32),
    9: ^bb1(%arg2 : i32),
    10: ^bb4(%arg1 : i32),
    11: ^bb2(%arg2 : i32)
  ]
^bb1(%a1: i32):
  llvm.return
^bb2(%a2: i32):
  llvm.return
^bb3(%a3: i32):
  llvm.return
^bb4(%a4: i32):
  llvm.return
^bb5(%a5: i32):
  llvm.return
^bb6(%a6: i32):
  llvm.return
^bb7:
  llvm.return
}
// CHECK:       ^bb7:
// CHECK-NEXT:    llvm.return
// CHECK:       ^bb8(%{{.*}}: i32):
// CHECK-NEXT:    llvm.br ^bb6(
// CHECK:       ^bb9(%{{.*}}: i32):
// CHECK-NEXT:    llvm.br ^bb3(
// CHECK:       ^bb10(%{{.*}}: i32):
// CHECK-NEXT:    llvm.br ^bb5(
// CHECK:       ^bb11(%{{.*}}: i32):
// CHECK-NEXT:    llvm.br ^bb1(
// CHECK:       ^bb12(%{{.*}}: i32):
// CHECK-NEXT:    llvm.br ^bb4(
// CHECK:       ^bb13(%{{.*}}: i32):
// CHECK-NEXT:    llvm.br ^bb2(
