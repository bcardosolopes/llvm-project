; RUN: mlir-translate -import-llvm -mlir-import-call-srcloc -emit-expensive-warnings %s 2>&1 | FileCheck %s
; RUN: mlir-translate -import-llvm -mlir-import-call-srcloc %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck --check-prefix=LLVM %s

; Without the option, the import drops `!srcloc` on a call or an invoke, as
; before, and keeps it on inline asm.
; RUN: mlir-translate -import-llvm -emit-expensive-warnings %s 2>&1 \
; RUN:   | FileCheck --check-prefix=OFF %s

; clang puts one `!srcloc` cookie on a call to a function with the `error` or
; `warning` attribute, so that the backend's diagnostic about the call can name
; its source location.

declare void @warn()
declare i32 @__gxx_personality_v0(...)

; CHECK-NOT: unhandled metadata
; CHECK-LABEL: llvm.func @call_srcloc
; CHECK: llvm.call @warn() {srcloc = array<i64: 42>} : () -> ()
; CHECK: llvm.invoke @warn() to ^{{.*}} unwind ^{{.*}} {srcloc = array<i64: 77>} : () -> ()
; CHECK: llvm.inline_asm {{.*}}srcloc = array<i64: 93>

; LLVM-LABEL: define void @call_srcloc(
; LLVM: call void @warn(), !srcloc ![[CALL:[0-9]+]]
; LLVM: invoke void @warn()
; LLVM-NEXT: to label %{{.*}} unwind label %{{.*}}, !srcloc ![[INVOKE:[0-9]+]]
; LLVM-DAG: ![[CALL]] = !{i64 42}
; LLVM-DAG: ![[INVOKE]] = !{i64 77}

; OFF: warning: unhandled metadata: {{.*}}!srcloc
; OFF-LABEL: llvm.func @call_srcloc
; OFF: llvm.call @warn() : () -> ()
; OFF: llvm.invoke @warn() to ^{{.*}} unwind ^{{.*}} : () -> ()
; OFF: llvm.inline_asm {{.*}}srcloc = array<i64: 93>

define void @call_srcloc() personality ptr @__gxx_personality_v0 {
  call void @warn(), !srcloc !0
  invoke void @warn() to label %cont unwind label %lpad, !srcloc !1
cont:
  call void asm sideeffect "nop", ""(), !srcloc !2
  ret void
lpad:
  %lp = landingpad { ptr, i32 } cleanup
  ret void
}

!0 = !{i64 42}
!1 = !{i64 77}
!2 = !{i64 93}
