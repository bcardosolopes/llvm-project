; RUN: rm -rf %t && split-file %s %t
; RUN: opt -passes=globalopt -globalopt-static-init-units -S %t/tagged.ll \
; RUN:   | FileCheck %s --check-prefix=TAGGED
; RUN: opt -passes=globalopt -S %t/untagged.ll | FileCheck %s --check-prefix=UNTAGGED

; A zero memset of a zero-initialized global looks like a no-op to the
; evaluator. Once a constructor of another unit that failed to evaluate has
; run, the global need not be zero any more, and a tagged constructor may not
; write another unit's variable: b_late, which zeroes a.o's @foreign after
; a_early stored an unknown value there, stays. b_own zeroes its own unit's
; variable and is still evaluated away (-globalopt-static-init-units).
; Without tags a lone zero memset is a no-op as before.

; TAGGED: @llvm.global_ctors = appending global [2 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 102, ptr @a_early, ptr null }, { i32, ptr, ptr } { i32 65535, ptr @b_late, ptr null }]
; TAGGED-NOT: @b_own

; UNTAGGED: @llvm.global_ctors = appending global [0 x { i32, ptr, ptr }] zeroinitializer

;--- tagged.ll
@foreign = global i32 0, !static_init_unit !0
@own = global i32 0, !static_init_unit !1
@llvm.global_ctors = appending global [3 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 102, ptr @a_early, ptr null }, { i32, ptr, ptr } { i32 65535, ptr @b_late, ptr null }, { i32, ptr, ptr } { i32 65535, ptr @b_own, ptr null }]

declare i32 @external()
declare void @llvm.memset.p0.i64(ptr nocapture writeonly, i8, i64, i1 immarg)

define internal void @a_early() !static_init_unit !0 {
  %v = call i32 @external()
  store i32 %v, ptr @foreign
  ret void
}

define internal void @b_late() !static_init_unit !1 {
  call void @llvm.memset.p0.i64(ptr @foreign, i8 0, i64 4, i1 false)
  ret void
}

define internal void @b_own() !static_init_unit !1 {
  call void @llvm.memset.p0.i64(ptr @own, i8 0, i64 4, i1 false)
  ret void
}

define i32 @read_foreign() {
  %v = load i32, ptr @foreign
  ret i32 %v
}

!0 = !{!"a.o"}
!1 = !{!"b.o"}

;--- untagged.ll
@g = global i32 0
@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @zero, ptr null }]

declare void @llvm.memset.p0.i64(ptr nocapture writeonly, i8, i64, i1 immarg)

define internal void @zero() {
  call void @llvm.memset.p0.i64(ptr @g, i8 0, i64 4, i1 false)
  ret void
}
