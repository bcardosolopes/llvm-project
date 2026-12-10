; RUN: mlir-translate -import-llvm %s | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck --check-prefix=LLVM %s

; An externally initialized global keeps the flag through the import and the
; export; a plain global does not get it.

; CHECK: llvm.mlir.global internal @selref({{.*}}) {{{.*}}externally_initialized{{.*}}}
; CHECK: llvm.mlir.global internal @plain(
; CHECK-NOT: externally_initialized
; CHECK-SAME: : i32

; LLVM: @selref = internal externally_initialized global i32 1
; LLVM: @plain = internal global i32 2

@selref = internal externally_initialized global i32 1
@plain = internal global i32 2
