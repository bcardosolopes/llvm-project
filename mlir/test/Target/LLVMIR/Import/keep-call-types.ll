; RUN: mlir-translate -import-llvm -keep-call-types %s | FileCheck %s
; RUN: mlir-translate -import-llvm %s | FileCheck --check-prefix=DEFAULT %s
; RUN: mlir-translate -import-llvm -keep-call-types %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck --check-prefix=ROUND %s

; With -keep-call-types, a direct call whose type differs from the type of its
; variadic callee keeps its own type: it calls through the callee's address,
; and the export writes the original call. A call of the callee's own type
; stays a direct call. By default, each becomes a call of the callee's type,
; which passes as variadic arguments what the call passes as named ones.

declare void @log(ptr, ...)
declare void @unprototyped(...)

; CHECK-LABEL: llvm.func @calls(
; CHECK-SAME:  %[[FMT:[a-zA-Z0-9]+]]: !llvm.ptr, %[[X:[a-zA-Z0-9]+]]: i64
; CHECK:       %[[LOG:.*]] = llvm.mlir.addressof @log : !llvm.ptr
; CHECK:       llvm.call %[[LOG]](%[[FMT]], %[[X]]) : !llvm.ptr, (!llvm.ptr, i64) -> ()
; CHECK:       llvm.call @log(%[[FMT]], %[[X]]) vararg(!llvm.func<void (ptr, ...)>) : (!llvm.ptr, i64) -> ()
; CHECK:       %[[UNPROTO:.*]] = llvm.mlir.addressof @unprototyped : !llvm.ptr
; CHECK:       llvm.call %[[UNPROTO]](%[[X]]) : !llvm.ptr, (i64) -> ()
; DEFAULT-LABEL: llvm.func @calls(
; DEFAULT-COUNT-2: llvm.call @log({{.*}}) vararg(!llvm.func<void (ptr, ...)>)
; DEFAULT:       llvm.call @unprototyped({{.*}}) vararg(!llvm.func<void (...)>)
; ROUND-LABEL: define void @calls(
; ROUND:       call void @log(ptr %0, i64 %1)
; ROUND:       call void (ptr, ...) @log(ptr %0, i64 %1)
; ROUND:       call void @unprototyped(i64 %1)
define void @calls(ptr %fmt, i64 %x) {
  call void @log(ptr %fmt, i64 %x)
  call void (ptr, ...) @log(ptr %fmt, i64 %x)
  call void @unprototyped(i64 %x)
  ret void
}
