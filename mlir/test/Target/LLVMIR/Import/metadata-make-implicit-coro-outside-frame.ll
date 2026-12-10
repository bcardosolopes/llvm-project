; RUN: mlir-translate -import-llvm -emit-expensive-warnings %s 2>&1 | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s --check-prefix=ROUNDTRIP

; `!make.implicit` marks a null check the target may fold into a faulting load,
; and `!coro.outside.frame` keeps an alloca out of the coroutine frame. Both
; nodes are `!{}`, so presence is the whole content.

; CHECK-NOT: dropped metadata

; CHECK-LABEL: llvm.func @valueless
; ROUNDTRIP-LABEL: @valueless
define i32 @valueless(i1 %c) {
entry:
  ; CHECK: llvm.alloca {{.*}}llvm.coro_outside_frame
  ; ROUNDTRIP: alloca i32, align 4, !coro.outside.frame ![[EMPTY:[0-9]+]]
  %a = alloca i32, !coro.outside.frame !0
  ; CHECK: llvm.cond_br {{.*}}llvm.make_implicit
  ; ROUNDTRIP: br i1 %{{.*}}, !make.implicit ![[EMPTY]]
  br i1 %c, label %t, label %e, !make.implicit !0
t:
  ret i32 1
e:
  ret i32 0
}

; `!make.implicit` is not a branch-only kind, so the writer does not filter by
; carrier: `GuardUtils` reads it off a guard call, `Local`'s switch-to-branch
; rewrite off a switch, and `CodeGenPrepare` off a select. Pin one of those so
; narrowing the writer to terminators would be red rather than silent.
declare void @sink()

; Plain directives, not labelled ones: FileCheck scopes captured variables to a
; label block, and `EMPTY` is captured above.
; CHECK: llvm.func @make_implicit_on_a_call
; ROUNDTRIP: @make_implicit_on_a_call
define void @make_implicit_on_a_call() {
  ; CHECK: llvm.call @sink() {{.*}}llvm.make_implicit
  ; ROUNDTRIP: call void @sink(), !make.implicit ![[EMPTY]]
  call void @sink(), !make.implicit !0
  ret void
}

; An unmarked branch must stay unmarked.
; CHECK-LABEL: llvm.func @plain
; CHECK: llvm.cond_br
; CHECK-NOT: llvm.make_implicit
; ROUNDTRIP: @plain
; ROUNDTRIP: br i1 %{{.*}}, label
; ROUNDTRIP-NOT: !make.implicit
define i32 @plain(i1 %c) {
  br i1 %c, label %t, label %e
t:
  ret i32 1
e:
  ret i32 0
}

!0 = !{}

; ROUNDTRIP: ![[EMPTY]] = !{}
