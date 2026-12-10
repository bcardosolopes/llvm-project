// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s
// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s \
// RUN:   | FileCheck %s --check-prefix=AS-WRITTEN

// A constant GEP in a global's initializer translates as written with
// `llvm.as_written`; without it, the initializer's builder (a TargetFolder)
// canonicalizes it to an i8 GEP. With -moved-pass-translation (an export
// of moved LLVM passes) no initializer is folded with the DataLayout.

llvm.mlir.global external @global() {addr_space = 0 : i32} : !llvm.array<75 x struct<(i32, i32, i32, i8, i8)>>

// CHECK: @table = private unnamed_addr constant [1 x ptr] [ptr getelementptr inbounds ([75 x { i32, i32, i32, i8, i8 }], ptr @global, i64 0, i64 6, i32 0)]
llvm.mlir.global private unnamed_addr constant @table() {addr_space = 0 : i32} : !llvm.array<1 x ptr> {
  %0 = llvm.mlir.addressof @global : !llvm.ptr
  %1 = llvm.mlir.constant(0 : i64) : i64
  %2 = llvm.mlir.constant(6 : i64) : i64
  %3 = llvm.getelementptr inbounds %0[%1, %2, 0] {llvm.as_written} : (!llvm.ptr, i64, i64) -> !llvm.ptr, !llvm.array<75 x struct<(i32, i32, i32, i8, i8)>>
  %4 = llvm.mlir.undef : !llvm.array<1 x ptr>
  %5 = llvm.insertvalue %3, %4[0] : !llvm.array<1 x ptr>
  llvm.return %5 : !llvm.array<1 x ptr>
}

// CHECK: @canonical = private unnamed_addr constant [1 x ptr] [ptr getelementptr inbounds nuw (i8, ptr @global, i64 96)]
// AS-WRITTEN: @canonical = private unnamed_addr constant [1 x ptr] [ptr getelementptr inbounds ([75 x { i32, i32, i32, i8, i8 }], ptr @global, i64 0, i64 6, i32 0)]
llvm.mlir.global private unnamed_addr constant @canonical() {addr_space = 0 : i32} : !llvm.array<1 x ptr> {
  %0 = llvm.mlir.addressof @global : !llvm.ptr
  %1 = llvm.mlir.constant(0 : i64) : i64
  %2 = llvm.mlir.constant(6 : i64) : i64
  %3 = llvm.getelementptr inbounds %0[%1, %2, 0] : (!llvm.ptr, i64, i64) -> !llvm.ptr, !llvm.array<75 x struct<(i32, i32, i32, i8, i8)>>
  %4 = llvm.mlir.undef : !llvm.array<1 x ptr>
  %5 = llvm.insertvalue %3, %4[0] : !llvm.array<1 x ptr>
  llvm.return %5 : !llvm.array<1 x ptr>
}

// CHECK: @size = global i64 4
// AS-WRITTEN: @size = global i64 ptrtoint (ptr getelementptr (i32, ptr null, i32 1) to i64)
llvm.mlir.global external @size() {addr_space = 0 : i32} : i64 {
  %0 = llvm.mlir.zero : !llvm.ptr
  %1 = llvm.getelementptr %0[1] : (!llvm.ptr) -> !llvm.ptr, i32
  %2 = llvm.ptrtoint %1 : !llvm.ptr to i64
  llvm.return %2 : i64
}

llvm.mlir.global internal @defined() {addr_space = 0 : i32} : !llvm.array<4 x i32> {
  %0 = llvm.mlir.zero : !llvm.array<4 x i32>
  llvm.return %0 : !llvm.array<4 x i32>
}

// CHECK: @alias = alias i32, getelementptr inbounds nuw (i8, ptr @defined, i64 12)
// AS-WRITTEN: @alias = alias i32, getelementptr ([4 x i32], ptr @defined, i32 0, i32 3)
llvm.mlir.alias external @alias : i32 {
  %0 = llvm.mlir.addressof @defined : !llvm.ptr
  %1 = llvm.getelementptr %0[0, 3] : (!llvm.ptr) -> !llvm.ptr, !llvm.array<4 x i32>
  llvm.return %1 : !llvm.ptr
}
