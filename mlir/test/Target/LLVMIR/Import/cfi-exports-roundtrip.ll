; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir | FileCheck %s

; CHECK: !llvm.cfi_exports = !{![[#E0:]], ![[#E1:]]}
; CHECK-DAG: ![[#E0]] = !{ptr @foo, ptr @foo.cfi_jt}
; CHECK-DAG: ![[#E1]] = !{ptr @bar, ptr @bar.cfi_jt}

define void @foo() {
  ret void
}

define i32 @bar(i32 %x) {
  ret i32 %x
}

@foo.cfi_jt = alias void (), ptr @foo
@bar.cfi_jt = alias i32 (i32), ptr @bar

!llvm.cfi_exports = !{!0, !1}
!0 = !{ptr @foo, ptr @foo.cfi_jt}
!1 = !{ptr @bar, ptr @bar.cfi_jt}
