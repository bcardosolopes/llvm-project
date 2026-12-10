; RUN: mlir-translate -import-llvm %s | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s --check-prefix=CHECK-LLVM

; `!range` and `!noundef` on a load survive the import and the export.
; SelectionDAG honours `!range` only on a load that also carries `!noundef`.

@g = external global i8
@w = external global i32

; CHECK-LABEL: @range_and_noundef
; CHECK: llvm.load
; CHECK-SAME: noundef
; CHECK-SAME: range = #llvm.constant_range<i8, 0, 2>
; CHECK-LLVM-LABEL: define i8 @range_and_noundef(
; CHECK-LLVM: load i8, ptr @g, align 1, !range ![[$RANGE:[0-9]+]], !noundef ![[$EMPTY:[0-9]+]]
define i8 @range_and_noundef() {
  %v = load i8, ptr @g, align 1, !range !0, !noundef !1
  ret i8 %v
}

; A `!range` with several disjoint intervals folds into the enclosing range.

; CHECK-LABEL: @range_disjoint
; CHECK: llvm.load
; CHECK-SAME: range = #llvm.constant_range<i32, 1, 21>
; CHECK-LLVM-LABEL: define i32 @range_disjoint(
; CHECK-LLVM: load i32, ptr @w, align 4, !range ![[$HULL:[0-9]+]]{{$}}
define i32 @range_disjoint() {
  %v = load i32, ptr @w, align 4, !range !2
  ret i32 %v
}

; `!noundef` alone, next to the other load metadata the import keeps.

; CHECK-LABEL: @noundef_nonnull
; CHECK: llvm.load
; CHECK-SAME: nonnull
; CHECK-SAME: noundef
; CHECK-LLVM-LABEL: define ptr @noundef_nonnull(
; CHECK-LLVM: load ptr, ptr %{{.*}}, align 8, !nonnull ![[$EMPTY]], !noundef ![[$EMPTY]]
define ptr @noundef_nonnull(ptr %p) {
  %v = load ptr, ptr %p, align 8, !nonnull !1, !noundef !1
  ret ptr %v
}

; CHECK-LLVM-DAG: ![[$RANGE]] = !{i8 0, i8 2}
; CHECK-LLVM-DAG: ![[$EMPTY]] = !{}
; CHECK-LLVM-DAG: ![[$HULL]] = !{i32 1, i32 21}

!0 = !{i8 0, i8 2}
!1 = !{}
!2 = !{i32 1, i32 6, i32 10, i32 21}
