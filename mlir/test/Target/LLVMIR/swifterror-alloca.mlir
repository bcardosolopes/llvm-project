// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// CHECK-LABEL: define void @swifterror_alloca
// CHECK: alloca swifterror ptr, align 8
llvm.func @swifterror_alloca() {
  %0 = llvm.mlir.constant(1 : i32) : i32
  %1 = llvm.alloca %0 x !llvm.ptr {alignment = 8 : i64, llvm.swifterror} : (i32) -> !llvm.ptr
  llvm.call @callee(%1) : (!llvm.ptr) -> ()
  llvm.return
}

llvm.func @callee(!llvm.ptr {llvm.swifterror})
