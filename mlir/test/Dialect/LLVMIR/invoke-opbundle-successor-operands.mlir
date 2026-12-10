// RUN: mlir-opt %s | mlir-opt | FileCheck %s

// An invoke with both successor operands and operand bundle operands keeps
// each operand in its group across a round trip: the parser resolved the
// bundles' operands first, ahead of the successors' operands that
// operandSegmentSizes counts before them, so the groups came back swapped.

llvm.func @__gxx_personality_v0(...) -> i32
llvm.func @callee()

// CHECK-LABEL: @invoke_bundle_and_successor_operands
// CHECK-SAME: (%[[A:.+]]: i32, %[[B:.+]]: i32, %[[C:.+]]: i32)
// CHECK: llvm.invoke @callee() to ^[[N:.+]](%[[A]] : i32) unwind ^[[U:.+]](%[[B]] : i32) ["tag"(%[[C]] : i32)] : () -> ()
llvm.func @invoke_bundle_and_successor_operands(%a: i32, %b: i32, %c: i32) -> i32 attributes { personality = @__gxx_personality_v0 } {
  llvm.invoke @callee() to ^bb1(%a : i32) unwind ^bb2(%b : i32) ["tag"(%c : i32)] : () -> ()
^bb1(%x: i32):
  llvm.return %x : i32
^bb2(%y: i32):
  %lp = llvm.landingpad cleanup : !llvm.struct<(ptr, i32)>
  llvm.return %y : i32
}
