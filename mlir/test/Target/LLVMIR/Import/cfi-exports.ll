; RUN: mlir-translate -import-llvm -split-input-file %s | FileCheck %s

; CHECK: llvm.cfi_exports = {{\[}}[@foo, @foo.cfi_jt]]

define void @foo() {
  ret void
}

@foo.cfi_jt = alias void (), ptr @foo

!llvm.cfi_exports = !{!0}
!0 = !{ptr @foo, ptr @foo.cfi_jt}

; // -----

; Multiple exports
; CHECK: llvm.cfi_exports = {{\[}}[@bar, @bar.cfi_jt], [@baz, @baz.cfi_jt]]

define void @bar() {
  ret void
}

define i32 @baz(i32 %x) {
  ret i32 %x
}

@bar.cfi_jt = alias void (), ptr @bar
@baz.cfi_jt = alias i32 (i32), ptr @baz

!llvm.cfi_exports = !{!0, !1}
!0 = !{ptr @bar, ptr @bar.cfi_jt}
!1 = !{ptr @baz, ptr @baz.cfi_jt}
