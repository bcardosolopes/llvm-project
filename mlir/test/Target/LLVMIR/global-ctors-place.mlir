// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s \
// RUN:   | FileCheck %s
// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s --check-prefix=DEFAULT

// With -moved-pass-translation, `llvm.global_ctors` and `llvm.global_dtors`
// are translated where their operations are among the globals, not after
// every other global as without it.

// DEFAULT:      @first = global i32 0
// DEFAULT-NEXT: @middle = global i32 1
// DEFAULT-NEXT: @last = global i32 2
// DEFAULT-NEXT: @llvm.global_ctors = appending global
// DEFAULT-NEXT: @llvm.global_dtors = appending global

// CHECK:      @first = global i32 0
// CHECK-NEXT: @llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 0, ptr @ctor, ptr null }]
// CHECK-NEXT: @middle = global i32 1
// CHECK-NEXT: @llvm.global_dtors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 0, ptr @dtor, ptr null }]
// CHECK-NEXT: @last = global i32 2

llvm.mlir.global external @first(0 : i32) : i32
llvm.mlir.global_ctors ctors = [@ctor], priorities = [0 : i32], data = [#llvm.zero]
llvm.mlir.global external @middle(1 : i32) : i32
llvm.mlir.global_dtors dtors = [@dtor], priorities = [0 : i32], data = [#llvm.zero]
llvm.mlir.global external @last(2 : i32) : i32

llvm.func @ctor() {
  llvm.return
}

llvm.func @dtor() {
  llvm.return
}
