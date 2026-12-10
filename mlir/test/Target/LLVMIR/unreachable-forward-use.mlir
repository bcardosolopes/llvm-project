// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// In unreachable code an operand may be defined after its use: by the
// operation itself, later in its block, or in a block translated later.

// CHECK-LABEL: define void @forward_uses
llvm.func @forward_uses(%arg0: i1) {
  llvm.return
// CHECK: [[B1:[0-9]+]]:
// CHECK-NEXT: %[[SELF:[0-9]+]] = xor i1 %0, %[[SELF]]
// CHECK-NEXT: %[[LATER:[0-9]+]] = and i1 %[[SELF]], %[[DEF:[0-9]+]]
// CHECK-NEXT: %[[DEF]] = or i1 %[[LATER]], %[[OTHER:[0-9]+]]
// CHECK-NEXT: br label
^bb1:
  %0 = llvm.xor %arg0, %0 : i1
  %1 = llvm.and %0, %2 : i1
  %2 = llvm.or %1, %3 : i1
  llvm.br ^bb2
// CHECK: %[[OTHER]] = xor i1 %[[DEF]], %0
^bb2:
  %3 = llvm.xor %2, %arg0 : i1
  llvm.br ^bb1
}
