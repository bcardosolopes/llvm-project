// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation \
// RUN:   -mlir-print-llvmir-uselistorder %s | FileCheck %s

// A block whose address is taken has one use by a constant, its
// BlockAddress, which the bitcode reader gives last. A block's order in
// `llvm.use_list_orders` with one more place than the block's uses by
// instructions places that use too: its place is the last of the reader's.
// The reader gives ^bb3's uses by instructions as the branch of ^bb2, then
// the branch of ^bb1 (places 0 and 1). The order puts the BlockAddress's
// use (place 2) first, then ^bb1's branch, then ^bb2's, as LLVM leaves it
// after the RAUW of a block whose address is taken.
// CHECK-LABEL: define void @first(
// CHECK: preds = %2, %3
// CHECK: uselistorder label %4, { 2, 1, 0 }
llvm.mlir.global external constant @first_address() {addr_space = 0 : i32} : !llvm.ptr {
  %0 = llvm.blockaddress <function = @first, tag = <id = 0>> : !llvm.ptr
  llvm.return %0 : !llvm.ptr
}
llvm.func @first(%arg0: i1) attributes {
    llvm.use_list_orders = array<i32: 5, 4, 3, 2, 1, 0>} {
  llvm.cond_br %arg0, ^bb1, ^bb2
^bb1:
  llvm.br ^bb3
^bb2:
  llvm.br ^bb3
^bb3:
  llvm.blocktag <id = 0>
  llvm.return
}

// An order of as many places as the uses by instructions orders those, and
// the BlockAddress's use stays last, as before.
// CHECK-LABEL: define void @last(
// CHECK: preds = %2, %3
// CHECK: uselistorder label %4, { 1, 0, 2 }
llvm.mlir.global external constant @last_address() {addr_space = 0 : i32} : !llvm.ptr {
  %0 = llvm.blockaddress <function = @last, tag = <id = 1>> : !llvm.ptr
  llvm.return %0 : !llvm.ptr
}
llvm.func @last(%arg0: i1) attributes {
    llvm.use_list_orders = array<i32: 5, 4, 2, 1, 0>} {
  llvm.cond_br %arg0, ^bb1, ^bb2
^bb1:
  llvm.br ^bb3
^bb2:
  llvm.br ^bb3
^bb3:
  llvm.blocktag <id = 1>
  llvm.return
}

// Without an order the uses are as the reader gives them.
// CHECK-LABEL: define void @none(
// CHECK: preds = %3, %2
// CHECK-NOT: uselistorder
// CHECK: }
llvm.mlir.global external constant @none_address() {addr_space = 0 : i32} : !llvm.ptr {
  %0 = llvm.blockaddress <function = @none, tag = <id = 2>> : !llvm.ptr
  llvm.return %0 : !llvm.ptr
}
llvm.func @none(%arg0: i1) {
  llvm.cond_br %arg0, ^bb1, ^bb2
^bb1:
  llvm.br ^bb3
^bb2:
  llvm.br ^bb3
^bb3:
  llvm.blocktag <id = 2>
  llvm.return
}
