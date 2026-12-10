; A call's single `!prof` weight, its execution count, survives the import
; and the export, and so does the i64 width of merged counts
; (MDNode::getMergedProfMetadata).

; RUN: mlir-translate -import-llvm %s | FileCheck %s --check-prefix=MLIR
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s --check-prefix=LLVM

; MLIR-LABEL: llvm.func @f
; MLIR: llvm.call @g() {branch_weights = array<i32: 42>}
; MLIR: llvm.call @g() : () -> ()
; MLIR: llvm.call @g() {branch_weights = array<i32: 190>, llvm.wide_branch_weights}

; LLVM-LABEL: define void @f
; LLVM: call void @g(), !prof ![[W:[0-9]+]]
; LLVM: call void @g(){{$}}
; LLVM: call void @g(), !prof ![[WIDE:[0-9]+]]
; LLVM-DAG: ![[W]] = !{!"branch_weights", i32 42}
; LLVM-DAG: ![[WIDE]] = !{!"branch_weights", i64 190}

declare void @g()

define void @f() {
  call void @g(), !prof !0
  call void @g()
  call void @g(), !prof !1
  ret void
}

!0 = !{!"branch_weights", i32 42}
!1 = !{!"branch_weights", i64 190}
