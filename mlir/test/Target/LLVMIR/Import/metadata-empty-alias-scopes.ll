; RUN: mlir-translate -import-llvm %s | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir -mlir-llvm-export-empty-alias-scopes | FileCheck %s --check-prefix=EXPORT

; An empty `!noalias` node is kept through the import and the export.

; CHECK-LABEL: @empty_noalias
; CHECK: llvm.load %{{.*}} {alignment = 4 : i64, noalias_scopes = []}
; CHECK: llvm.load %{{.*}} {alignment = 4 : i64} :
; EXPORT-LABEL: @empty_noalias
; EXPORT: load i32, ptr %0, align 4, !noalias ![[EMPTY:[0-9]+]]
; EXPORT: load i32, ptr %0, align 4{{$}}
; EXPORT: ![[EMPTY]] = !{}
define i32 @empty_noalias(ptr %p) {
  %a = load i32, ptr %p, align 4, !noalias !0
  %b = load i32, ptr %p, align 4
  %c = add i32 %a, %b
  ret i32 %c
}

!0 = !{}
