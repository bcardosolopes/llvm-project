// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// `llvm.ptrtoaddr` exports as LLVM 22's `ptrtoaddr`, of the result type the
// op names: as an instruction, and folded into a constant expression in a
// global's initializer.

module attributes {llvm.data_layout = "p1:64:64:64:32"} {
  llvm.mlir.global external @g(0 : i32) : i32
  // CHECK: @cast = global i64 ptrtoaddr (ptr @g to i64)
  llvm.mlir.global external @cast() : i64 {
    %0 = llvm.mlir.addressof @g : !llvm.ptr
    %1 = llvm.ptrtoaddr %0 : !llvm.ptr to i64
    llvm.return %1 : i64
  }

  // CHECK-LABEL: define i64 @scalar(
  // CHECK: %[[A:.+]] = ptrtoaddr ptr %{{.+}} to i64
  // CHECK: ret i64 %[[A]]
  llvm.func @scalar(%p: !llvm.ptr) -> i64 {
    %0 = llvm.ptrtoaddr %p : !llvm.ptr to i64
    llvm.return %0 : i64
  }

  // CHECK-LABEL: define <2 x i32> @vector(
  // CHECK: ptrtoaddr <2 x ptr addrspace(1)> %{{.+}} to <2 x i32>
  llvm.func @vector(%p: vector<2x!llvm.ptr<1>>) -> vector<2xi32> {
    %0 = llvm.ptrtoaddr %p : vector<2x!llvm.ptr<1>> to vector<2xi32>
    llvm.return %0 : vector<2xi32>
  }
}
