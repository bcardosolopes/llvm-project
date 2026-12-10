; RUN: opt -passes=globalopt -globalopt-static-init-units -S %s | FileCheck %s
; RUN: opt -passes=globalopt -S %s | FileCheck %s --check-prefix=OFF

; A module linked from several translation units before any was optimized tags
; each unit's constructors and non-constant variables with one
; !static_init_unit node. Unit a's priority-102 constructor calls out of the
; module, so it cannot be evaluated; that stops the evaluation of every
; untagged constructor of a later priority. With -globalopt-static-init-units
; it does not stop a tagged one whose unit has no failure at an earlier
; priority and whose evaluation stays within its own unit's variables and
; constants. Without it (the default) no constructor after a_early is tried.

@llvm.global_ctors = appending global [8 x { i32, ptr, ptr }] [
  { i32, ptr, ptr } { i32 102, ptr @a_early, ptr null },
  { i32, ptr, ptr } { i32 200, ptr @d_mid, ptr null },
  { i32, ptr, ptr } { i32 65535, ptr @b_init, ptr null },
  { i32, ptr, ptr } { i32 65535, ptr @a_late, ptr null },
  { i32, ptr, ptr } { i32 65535, ptr @c_reads_a, ptr null },
  { i32, ptr, ptr } { i32 65535, ptr @c_own, ptr null },
  { i32, ptr, ptr } { i32 65535, ptr @d_late, ptr null },
  { i32, ptr, ptr } { i32 65535, ptr @untagged_init, ptr null }
]

; CHECK: @llvm.global_ctors = appending global [6 x { i32, ptr, ptr }]
; CHECK-SAME: { i32 102, ptr @a_early, ptr null }
; CHECK-SAME: { i32 200, ptr @d_mid, ptr null }
; CHECK-SAME: { i32 65535, ptr @a_late, ptr null }
; CHECK-SAME: { i32 65535, ptr @c_reads_a, ptr null }
; CHECK-SAME: { i32 65535, ptr @d_late, ptr null }
; CHECK-SAME: { i32 65535, ptr @untagged_init, ptr null }]

; OFF: @llvm.global_ctors = appending global [8 x { i32, ptr, ptr }]
; OFF: @a.table = {{.*}}constant i32 7{{$}}
; OFF: @b.var = {{.*}}global i32 0, !static_init_unit
; OFF: @b.copy = {{.*}}global i32 0, !static_init_unit
; OFF: @c.own = {{.*}}global i32 0, !static_init_unit
; OFF: @untagged = {{.*}}global i32 0{{$}}

@a.early = global i32 0, !static_init_unit !0
@a.late = global i32 0, !static_init_unit !0
; A constant needs no unit: any unit may read it, and the tag goes.
; CHECK: @a.table = {{.*}}constant i32 7{{$}}
@a.table = constant i32 7, !static_init_unit !0

; b's constructor reads a's constant and writes only b's variables.
; CHECK: @b.var = {{.*}}global i32 1, !static_init_unit
; CHECK: @b.copy = {{.*}}global i32 7, !static_init_unit
@b.var = global i32 0, !static_init_unit !1
@b.copy = global i32 0, !static_init_unit !1

; c's first constructor reads a variable of a, so it stays; its second, of
; the same priority, is still evaluated.
; CHECK: @c.var = {{.*}}global i32 0, !static_init_unit
; CHECK: @c.own = {{.*}}global i32 3, !static_init_unit
@c.var = global i32 0, !static_init_unit !2
@c.own = global i32 0, !static_init_unit !2

; d failed at priority 200, so its later constructor stays.
; CHECK: @d.var = {{.*}}global i32 0, !static_init_unit
@d.var = global i32 0, !static_init_unit !3

; An untagged constructor keeps the default rule.
; CHECK: @untagged = {{.*}}global i32 0{{$}}
@untagged = global i32 0

declare i32 @external()

define internal void @a_early() !static_init_unit !0 {
  %v = call i32 @external()
  store i32 %v, ptr @a.early
  ret void
}

define internal void @a_late() !static_init_unit !0 {
  store i32 2, ptr @a.late
  ret void
}

define internal void @b_init() !static_init_unit !1 {
  store i32 1, ptr @b.var
  %k = load i32, ptr @a.table
  store i32 %k, ptr @b.copy
  ret void
}

define internal void @c_reads_a() !static_init_unit !2 {
  %v = load i32, ptr @a.early
  store i32 %v, ptr @c.var
  ret void
}

define internal void @c_own() !static_init_unit !2 {
  store i32 3, ptr @c.own
  ret void
}

define internal void @d_mid() !static_init_unit !3 {
  store i32 4, ptr @a.late
  ret void
}

define internal void @d_late() !static_init_unit !3 {
  store i32 5, ptr @d.var
  ret void
}

define internal void @untagged_init() {
  store i32 6, ptr @untagged
  ret void
}

!0 = !{!"a.o"}
!1 = !{!"b.o"}
!2 = !{!"c.o"}
!3 = !{!"d.o"}

; The pieces of a global that GlobalOpt splits keep its unit.
; CHECK: @split.0 = internal {{.*}}global i32 0, {{.*}}!static_init_unit ![[B:[0-9]+]]
; CHECK: @split.1 = internal {{.*}}global i32 0, {{.*}}!static_init_unit ![[B]]
@split = internal global { i32, i32 } zeroinitializer, !static_init_unit !1

define void @set_split(i32 %v) {
  store i32 %v, ptr @split
  store i32 %v, ptr getelementptr inbounds ({ i32, i32 }, ptr @split, i32 0, i32 1)
  ret void
}

define i32 @get_split() {
  %a = load i32, ptr @split
  %b = load i32, ptr getelementptr inbounds ({ i32, i32 }, ptr @split, i32 0, i32 1)
  %s = add i32 %a, %b
  ret i32 %s
}
