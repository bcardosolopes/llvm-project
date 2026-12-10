; RUN: mlir-translate -import-llvm -emit-expensive-warnings %s 2>&1 | FileCheck %s \
; RUN:   --implicit-check-not="dropped function metadata"
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s --check-prefix=ROUNDTRIP

; A node that is not exactly two 32-bit words is reported, not truncated.
; CHECK: warning: unhandled function metadata: !{{[0-9]+}} = !{i32 5} on ptr @one_word
; CHECK: warning: unhandled function metadata: !{{[0-9]+}} = !{i64 3238382334, i32 42} on ptr @wide_word

; The first word has its top bit set, which is what the export path must not
; assert on.
; CHECK-LABEL: llvm.func @sanitized
; CHECK-SAME: func_sanitize = array<i32: -1056584962, 42>
; ROUNDTRIP: define i32 @sanitized(){{.*}} !func_sanitize ![[FS:[0-9]+]]
define i32 @sanitized() !func_sanitize !0 {
  ret i32 0
}

; CHECK-LABEL: llvm.func @one_word
; CHECK-NOT: func_sanitize
; ROUNDTRIP: define void @one_word()
; ROUNDTRIP-NOT: !func_sanitize
define void @one_word() !func_sanitize !1 {
  ret void
}

; CHECK-LABEL: llvm.func @wide_word
; CHECK-NOT: func_sanitize
; ROUNDTRIP: define void @wide_word()
; ROUNDTRIP-NOT: !func_sanitize
define void @wide_word() !func_sanitize !2 {
  ret void
}

; CHECK-LABEL: llvm.func @decl
; CHECK-SAME: func_sanitize = array<i32: -1056584962, 42>
; ROUNDTRIP: declare !func_sanitize ![[FS]] i32 @decl()
declare !func_sanitize !0 i32 @decl()

!0 = !{i32 3238382334, i32 42}
!1 = !{i32 5}
!2 = !{i64 3238382334, i32 42}

; ROUNDTRIP: ![[FS]] = !{i32 -1056584962, i32 42}
