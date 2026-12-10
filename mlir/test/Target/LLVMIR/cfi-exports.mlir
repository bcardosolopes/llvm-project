// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// CHECK: !llvm.cfi_exports = !{![[#E0:]]}
// CHECK: ![[#E0]] = !{ptr @foo, ptr @foo.cfi_jt}

module attributes {llvm.cfi_exports = [[@foo, @foo.cfi_jt]]} {
  llvm.mlir.alias external @foo.cfi_jt : !llvm.func<void ()> {
    %0 = llvm.mlir.addressof @foo : !llvm.ptr
    llvm.return %0 : !llvm.ptr
  }
  llvm.func @foo() {
    llvm.return
  }
}
