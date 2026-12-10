// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation \
// RUN:   -mlir-print-llvmir-uselistorder %s | FileCheck %s

// `llvm.use_list_orders` gives a function's values the use-list order LLVM
// passes left, as places in the order the bitcode reader gives the uses. It
// starts with the number of values the function had when it was recorded.

// The reader gives the argument's uses newest first: the mul, then the add's
// two operands, the second first. The function records them oldest first.
// CHECK-LABEL: define i32 @argument(
// CHECK: uselistorder i32 %0, { 2, 1, 0 }
llvm.func @argument(%arg0: i32) -> i32 attributes {
    llvm.use_list_orders = array<i32: 4, 0, 3, 2, 1, 0>} {
  %0 = llvm.add %arg0, %arg0 : i32
  %1 = llvm.mul %arg0, %0 : i32
  llvm.return %1 : i32
}

// A block's uses, its predecessors: ^bb3 (value 5, after the two arguments
// and three blocks) is reached from ^bb2 first, then ^bb1, by the reader;
// the function records the other order.
// CHECK-LABEL: define void @block(
// CHECK: preds = %3, %4
// CHECK: uselistorder label %5, { 1, 0 }
llvm.func @block(%arg0: i1, %arg1: i1) attributes {
    llvm.use_list_orders = array<i32: 6, 5, 2, 1, 0>} {
  llvm.cond_br %arg0, ^bb1, ^bb2
^bb1:
  llvm.br ^bb3
^bb2:
  llvm.br ^bb3
^bb3:
  llvm.return
}

// An instruction's uses, which the identity order leaves as the reader
// gives them.
// CHECK-LABEL: define i32 @identity(
// CHECK-NOT: uselistorder
// CHECK: }
llvm.func @identity(%arg0: i32) -> i32 attributes {
    llvm.use_list_orders = array<i32: 4, 2, 2, 0, 1>} {
  %0 = llvm.add %arg0, %arg0 : i32
  %1 = llvm.mul %0, %0 : i32
  llvm.return %1 : i32
}

// A function whose number of values changed since the order was recorded
// (it records 3, it has 4): the order is ignored.
// CHECK-LABEL: define i32 @stale(
// CHECK-NOT: uselistorder
// CHECK: }
llvm.func @stale(%arg0: i32) -> i32 attributes {
    llvm.use_list_orders = array<i32: 3, 0, 3, 2, 1, 0>} {
  %0 = llvm.add %arg0, %arg0 : i32
  %1 = llvm.mul %arg0, %0 : i32
  llvm.return %1 : i32
}

// A global's uses in the function (value 2, the addressof): the IR mover
// drops what use-list records say of a constant, so the export writes their
// order as metadata for LTO to apply.
// CHECK-LABEL: define void @global(
// CHECK-SAME: !mlir.use_list_orders ![[$G:[0-9]+]]
// CHECK-NOT: uselistorder ptr @g
llvm.mlir.global external @g(0 : i32) : i32
llvm.func @global(%arg0: i32) attributes {
    llvm.use_list_orders = array<i32: 3, 2, 2, 1, 0>} {
  %0 = llvm.mlir.addressof @g : !llvm.ptr
  llvm.store %arg0, %0 : i32, !llvm.ptr
  llvm.store %arg0, %0 : i32, !llvm.ptr
  llvm.return
}

// The uses of a global by name (`llvm.global_use_list_orders`), a call's
// callee among them: the export writes them as metadata too.
// CHECK-LABEL: define void @calls(
// CHECK-SAME: !mlir.use_list_orders ![[$C:[0-9]+]]
llvm.func @callee()
llvm.func @calls() attributes {
    llvm.global_use_list_orders = [@callee, array<i32: 1, 0>]} {
  llvm.call @callee() : () -> ()
  llvm.call @callee() : () -> ()
  llvm.return
}

// An intrinsic, named without its overload suffix.
// CHECK-LABEL: define void @intrinsic(
// CHECK-SAME: !mlir.use_list_orders ![[$I:[0-9]+]]
llvm.func @intrinsic(%arg0: !llvm.ptr, %arg1: !llvm.ptr, %arg2: i64) attributes {
    llvm.global_use_list_orders = [@llvm.memcpy, array<i32: 1, 0>]} {
  "llvm.intr.memcpy"(%arg0, %arg1, %arg2) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i64) -> ()
  "llvm.intr.memcpy"(%arg1, %arg0, %arg2) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i64) -> ()
  llvm.return
}

// The metadata, at the end of the module.
// CHECK: ![[$G]] = !{ptr @g, [2 x i32] [i32 1, i32 0]}
// CHECK: ![[$C]] = !{ptr @callee, [2 x i32] [i32 1, i32 0]}
// CHECK: ![[$I]] = !{ptr @llvm.memcpy.p0.p0.i64, [2 x i32] [i32 1, i32 0]}
