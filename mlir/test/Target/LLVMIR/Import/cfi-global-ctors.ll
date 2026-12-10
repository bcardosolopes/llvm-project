; RUN: mlir-translate -import-llvm -split-input-file %s | FileCheck %s

; Test that global_ctors with a GEP constant expression (from CFI jump tables)
; falls back to regular GlobalOp import with an initializer region.

; CHECK: llvm.mlir.global appending @llvm.global_ctors()
; CHECK-SAME: !llvm.array<2 x struct<(i32, ptr, ptr)>>
; CHECK: llvm.mlir.addressof @".cfi.jumptable"
; CHECK: llvm.getelementptr inbounds
; CHECK: llvm.mlir.addressof @plain_ctor
; CHECK: llvm.return
@.cfi.jumptable = global [100 x [4 x i8]] zeroinitializer
@llvm.global_ctors = appending global [2 x { i32, ptr, ptr }] [
  { i32, ptr, ptr } { i32 65535, ptr @plain_ctor, ptr null },
  { i32, ptr, ptr } { i32 65535, ptr getelementptr inbounds ([100 x [4 x i8]], ptr @.cfi.jumptable, i64 0, i64 42), ptr null }
]

define void @plain_ctor() {
  ret void
}

; // -----

; Test that global_ctors with only plain function entries still uses
; GlobalCtorsOp (the optimized path).

; CHECK: llvm.mlir.global_ctors ctors = [@foo, @bar]
; CHECK-SAME: priorities = [0 : i32, 42 : i32]
; CHECK-SAME: data = [#llvm.zero, #llvm.zero]
@llvm.global_ctors = appending global [2 x { i32, ptr, ptr }] [
  { i32, ptr, ptr } { i32 0, ptr @foo, ptr null },
  { i32, ptr, ptr } { i32 42, ptr @bar, ptr null }
]

define void @foo() {
  ret void
}

define void @bar() {
  ret void
}
