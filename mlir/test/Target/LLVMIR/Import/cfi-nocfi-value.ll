; RUN: mlir-translate -import-llvm %s | FileCheck %s

; Test that NoCFIValue (no_cfi) in global initializers is imported correctly.
; The no_cfi constant returns the actual address of a function, bypassing
; the CFI jump table indirection.

; CHECK: llvm.mlir.global external @fn_ptr()
; CHECK: llvm.mlir.addressof @bar {llvm.no_cfi} : !llvm.ptr
; CHECK: llvm.return
@fn_ptr = global ptr no_cfi @bar

declare void @bar()
