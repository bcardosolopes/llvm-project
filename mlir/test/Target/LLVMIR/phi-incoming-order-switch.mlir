// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// Without `llvm.phi_positions`, the export orders a phi's incoming values by
// reverse block order, each terminator's successors last to first. The
// forwarding block the export gives a repeated successor takes the place of
// the edge it replaces.
// CHECK-LABEL: define i32 @default_order(
// CHECK: phi i32 [ 8, %{{[0-9]+}} ], [ 7, %{{[0-9]+}} ], [ %{{[0-9]+}}, %{{[0-9]+}} ], [ 5, %{{[0-9]+}} ]
llvm.func @default_order(%v: i32, %c: i1) -> i32 {
  %five = llvm.mlir.constant(5 : i32) : i32
  %seven = llvm.mlir.constant(7 : i32) : i32
  %eight = llvm.mlir.constant(8 : i32) : i32
  llvm.cond_br %c, ^pre, ^other
^pre:
  llvm.switch %v : i32, ^default [
    0: ^join(%five : i32),
    1: ^x,
    2: ^join(%five : i32)
  ]
^x:
  llvm.br ^join(%seven : i32)
^other:
  llvm.br ^join(%eight : i32)
^default:
  llvm.return %five : i32
^join(%p: i32):
  llvm.return %p : i32
}
