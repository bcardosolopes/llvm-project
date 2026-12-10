// RUN: mlir-opt %s -split-input-file -verify-diagnostics | mlir-opt | FileCheck %s

// CHECK-LABEL: @ptrtoaddr
// CHECK: llvm.ptrtoaddr %{{.+}} : !llvm.ptr to i64
// CHECK: llvm.ptrtoaddr %{{.+}} : vector<4x!llvm.ptr<1>> to vector<4xi32>
llvm.func @ptrtoaddr(%p: !llvm.ptr, %v: vector<4x!llvm.ptr<1>>) {
  %0 = llvm.ptrtoaddr %p : !llvm.ptr to i64
  %1 = llvm.ptrtoaddr %v : vector<4x!llvm.ptr<1>> to vector<4xi32>
  llvm.return
}

// -----

llvm.func @ptrtoaddr_not_pointer(%x: i64) {
  // expected-error@+1 {{operand #0 must be LLVM pointer type or LLVM dialect-compatible vector of LLVM pointer type}}
  %0 = llvm.ptrtoaddr %x : i64 to i64
  llvm.return
}
