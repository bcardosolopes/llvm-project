// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s | FileCheck %s

// With -moved-pass-translation, the blocks that make a switch's repeated
// successors distinct are created in the order of the edges they take, as
// LLVM numbers a terminator's successors, whatever the blocks' addresses:
// the case 2 edge's block, then case 3's, then case 4's (to ^bb1, ^bb2 and
// ^bb1 again). Without it they follow a map keyed by block address.

// CHECK-LABEL: define i32 @f(
// CHECK: switch i32 %{{.*}}, label %[[DEF:[0-9]+]] [
// CHECK-NEXT: i32 0, label %[[B1:[0-9]+]]
// CHECK-NEXT: i32 1, label %[[B2:[0-9]+]]
// CHECK-NEXT: i32 2, label %[[F2:[0-9]+]]
// CHECK-NEXT: i32 3, label %[[F3:[0-9]+]]
// CHECK-NEXT: i32 4, label %[[F4:[0-9]+]]
// CHECK-NEXT: ]
// CHECK: [[F2]]:
// CHECK-NEXT: phi i32 [ 1, %
// CHECK-NEXT: br label %[[B1]]
// CHECK: [[F3]]:
// CHECK-NEXT: phi i32 [ 2, %
// CHECK-NEXT: br label %[[B2]]
// CHECK: [[F4]]:
// CHECK-NEXT: phi i32 [ 3, %
// CHECK-NEXT: br label %[[B1]]
llvm.func @f(%arg0: i32, %arg1: i32) -> i32 {
  %c1 = llvm.mlir.constant(1 : i32) : i32
  %c2 = llvm.mlir.constant(2 : i32) : i32
  %c3 = llvm.mlir.constant(3 : i32) : i32
  llvm.switch %arg0 : i32, ^bb3 [
    0: ^bb1(%arg1 : i32),
    1: ^bb2(%arg1 : i32),
    2: ^bb1(%c1 : i32),
    3: ^bb2(%c2 : i32),
    4: ^bb1(%c3 : i32)
  ]
^bb1(%a: i32):
  llvm.return %a : i32
^bb2(%b: i32):
  llvm.return %b : i32
^bb3:
  llvm.return %arg0 : i32
}
