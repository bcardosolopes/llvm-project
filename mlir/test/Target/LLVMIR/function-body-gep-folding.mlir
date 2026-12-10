// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s
// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s \
// RUN:   | FileCheck %s --check-prefix=AS-WRITTEN

// A constant GEP in a function body. Without -moved-pass-translation the
// body's builder (a TargetFolder) folds it through SymbolicallyEvaluateGEP,
// which infers no-wrap flags: `inbounds` with a non-negative offset becomes
// `inbounds nuw`, and a GEP into a global of known size gains `inbounds`.
// With -moved-pass-translation (an export of moved LLVM passes) the body's
// constants translate as written, as LLVM passes build them with IRBuilder's
// default ConstantFolder.

llvm.mlir.global external @g() {addr_space = 0 : i32} : !llvm.array<64 x i8>

// CHECK-LABEL: define ptr @inbounds_gep(
// CHECK: ret ptr getelementptr inbounds nuw (i8, ptr @g, i64 10)
// AS-WRITTEN-LABEL: define ptr @inbounds_gep(
// AS-WRITTEN: ret ptr getelementptr inbounds (i8, ptr @g, i64 10)
llvm.func @inbounds_gep() -> !llvm.ptr {
  %0 = llvm.mlir.addressof @g : !llvm.ptr
  %1 = llvm.mlir.constant(10 : i64) : i64
  %2 = llvm.getelementptr inbounds %0[%1] : (!llvm.ptr, i64) -> !llvm.ptr, i8
  llvm.return %2 : !llvm.ptr
}

// CHECK-LABEL: define ptr @plain_gep(
// CHECK: ret ptr getelementptr inbounds nuw (i8, ptr @g, i64 10)
// AS-WRITTEN-LABEL: define ptr @plain_gep(
// AS-WRITTEN: ret ptr getelementptr (i8, ptr @g, i64 10)
llvm.func @plain_gep() -> !llvm.ptr {
  %0 = llvm.mlir.addressof @g : !llvm.ptr
  %1 = llvm.mlir.constant(10 : i64) : i64
  %2 = llvm.getelementptr %0[%1] : (!llvm.ptr, i64) -> !llvm.ptr, i8
  llvm.return %2 : !llvm.ptr
}
