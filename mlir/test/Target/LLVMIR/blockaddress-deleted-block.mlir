// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// A block address whose block was deleted (the function lists its tag in
// `llvm.deleted_block_tags`) is `inttoptr (i32 1 to ptr)`, as LLVM makes
// every use of a deleted block's address, global initializers included.

// CHECK: @table = global [2 x ptr] [ptr blockaddress(@f, %[[$LIVE:[0-9]+]]), ptr inttoptr (i32 1 to ptr)]
llvm.mlir.global external @table() : !llvm.array<2 x ptr> {
  %0 = llvm.blockaddress <function = @f, tag = <id = 0>> : !llvm.ptr
  %1 = llvm.blockaddress <function = @f, tag = <id = 1>> : !llvm.ptr
  %2 = llvm.mlir.undef : !llvm.array<2 x ptr>
  %3 = llvm.insertvalue %0, %2[0] : !llvm.array<2 x ptr>
  %4 = llvm.insertvalue %1, %3[1] : !llvm.array<2 x ptr>
  llvm.return %4 : !llvm.array<2 x ptr>
}

// CHECK-LABEL: define void @f(
// CHECK: store ptr inttoptr (i32 1 to ptr), ptr %0
// CHECK: [[$LIVE]]:
// CHECK-NEXT: ret void
llvm.func @f(%p: !llvm.ptr) attributes {llvm.deleted_block_tags = array<i32: 1>} {
  %0 = llvm.blockaddress <function = @f, tag = <id = 1>> : !llvm.ptr
  llvm.store %0, %p : !llvm.ptr, !llvm.ptr
  llvm.br ^bb1
^bb1:
  llvm.blocktag <id = 0>
  llvm.return
}
