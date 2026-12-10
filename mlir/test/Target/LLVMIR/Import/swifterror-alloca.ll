; RUN: mlir-translate -import-llvm %s | FileCheck %s

; An alloca that Swift passes as a swifterror argument keeps its mark.

; CHECK-LABEL: @swifterror_alloca
define void @swifterror_alloca() {
  ; CHECK: llvm.alloca %{{.*}} x !llvm.ptr {alignment = 8 : i64, llvm.swifterror}
  %1 = alloca swifterror ptr, align 8
  call void @callee(ptr swifterror %1)
  ret void
}

declare void @callee(ptr swifterror)
