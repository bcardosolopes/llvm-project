; RUN: mlir-translate -import-llvm -pass-import %s | FileCheck %s
; RUN: mlir-translate -import-llvm %s | FileCheck --check-prefix=BASE %s

; An empty node (what LLVM's TBAA struct shifting leaves for a part of the
; copy that holds no field) is an empty list in the pass import; the upstream
; import drops it.

declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)

; CHECK-LABEL: @cp_empty
; CHECK: llvm.intr.memcpy
; CHECK-SAME: tbaa_struct = []
; BASE-LABEL: @cp_empty
; BASE-NOT: tbaa_struct
define void @cp_empty(ptr %d, ptr %s) {
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 2, i1 false), !tbaa.struct !0
  ret void
}

!0 = !{}
