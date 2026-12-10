; Tests that the CopyProf runtime entry points are declared extern_weak on
; Android (the runtime is LD_PRELOADed or hosted in libc++_shared, neither of
; which is on every link line) or with -copyprof-weak-runtime-callbacks, and
; strong otherwise. Weak entry points may be null, so they are called through
; guarded wrappers.
;
; RUN: opt < %s -mtriple=aarch64-linux-android26 -passes='function(copyprof),function(copyprof-stores),module(copyprof-module)' -S | FileCheck %s --check-prefix=WEAK
; RUN: opt < %s -mtriple=aarch64-linux-android26 -passes='function(copyprof),function(copyprof-stores),module(copyprof-module)' -S | FileCheck %s --check-prefix=GUARD
; RUN: opt < %s -mtriple=x86_64-unknown-linux-gnu -copyprof-weak-runtime-callbacks -passes='function(copyprof),function(copyprof-stores),module(copyprof-module)' -S | FileCheck %s --check-prefix=WEAK
; RUN: opt < %s -mtriple=x86_64-unknown-linux-gnu -copyprof-weak-runtime-callbacks -passes='function(copyprof),function(copyprof-stores),module(copyprof-module)' -S | FileCheck %s --check-prefix=GUARD
; RUN: opt < %s -mtriple=x86_64-unknown-linux-gnu -passes='function(copyprof),function(copyprof-stores),module(copyprof-module)' -S | FileCheck %s --check-prefix=STRONG

define void @copy_ctor(ptr %this, ptr %other) "copyprof-copy-ctor"="16" {
entry:
  store i32 0, ptr %this
  ret void
}

define void @dtor(ptr %this) "copyprof-dtor"="16" {
entry:
  ret void
}

; GUARD-LABEL: define void @copy_ctor(
; GUARD-NEXT:  entry:
; GUARD-NEXT:    call void @__copyprof_copy_enter_callback.guarded(ptr %this, ptr %other, i64 16,
; GUARD-NEXT:    call void @__copyprof_store_callback.guarded(ptr %this, i64 4)
; GUARD-NEXT:    store i32 0, ptr %this
; GUARD-NEXT:    call void @__copyprof_copy_ctor_exit_callback.guarded(ptr %this, ptr %other, i64 16)
; GUARD-NEXT:    ret void

; GUARD-LABEL: define internal void @__copyprof_copy_enter_callback.guarded(
; GUARD-SAME:    #[[WRAP:[0-9]+]]
; GUARD-NEXT:    [[C:%.*]] = icmp ne ptr @__copyprof_copy_enter_callback, null
; GUARD-NEXT:    br i1 [[C]], label %call, label %ret
; GUARD:       call:
; GUARD-NEXT:    call void @__copyprof_copy_enter_callback(ptr %0, ptr %1, i64 %2, ptr %3)

; WEAK-DAG: declare extern_weak void @__copyprof_copy_enter_callback(
; WEAK-DAG: declare extern_weak void @__copyprof_copy_ctor_exit_callback(
; WEAK-DAG: declare extern_weak void @__copyprof_dtor_enter_callback(
; WEAK-DAG: declare extern_weak void @__copyprof_dtor_exit_callback(
; WEAK-DAG: declare extern_weak void @__copyprof_store_callback(
; WEAK-DAG: declare extern_weak void @__copyprof_init_once()

; GUARD-LABEL: define internal void @copyprof.module_ctor(
; GUARD:         icmp ne ptr @__copyprof_init_once, null
; GUARD:         call void @__copyprof_init_once()

; GUARD: attributes #[[WRAP]] = { disable_sanitizer_instrumentation noinline nounwind }

; STRONG-NOT: .guarded
; STRONG-DAG: declare void @__copyprof_copy_enter_callback(
; STRONG-DAG: declare void @__copyprof_dtor_exit_callback(
; STRONG-DAG: declare void @__copyprof_store_callback(
; STRONG-DAG: declare void @__copyprof_init_once()

