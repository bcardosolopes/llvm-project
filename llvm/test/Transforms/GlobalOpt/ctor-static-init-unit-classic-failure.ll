; RUN: rm -rf %t && split-file %s %t
; RUN: opt -S -passes=globalopt %t/x.ll | FileCheck %s --check-prefix=X
; RUN: opt -S -passes=globalopt %t/y.ll | FileCheck %s --check-prefix=Y
; RUN: opt -S -passes=globalopt %t/classic.ll \
; RUN:   | FileCheck %s --check-prefix=CLASSIC

; By default a !static_init_unit tag changes nothing: once a constructor
; cannot be evaluated, no constructor of a later priority is tried. A
; constructor that succeeds here only because the merged module shows it
; another unit's variable, function or constant fails in its unit's own
; pre-link GlobalOpt, which then tries no later constructor of that unit.
; -globalopt-static-init-units tries those later constructors anyway, and so
; folds a constructor that classic codegen keeps while another unit's
; earlier constructor, which cannot be evaluated, still writes the variable
; it reads and writes.

; x.ll: a_early (101) reads b's variable and folds. c_mid (200) cannot be
; evaluated; at run time it stores 41 to a.late, and a_late (300) then makes
; it 42. a_late stays, and a.late keeps its initializer.
; X: @llvm.global_ctors = appending global [2 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 200, ptr @c_mid, ptr null }, { i32, ptr, ptr } { i32 300, ptr @a_late, ptr null }]
; X: @a.late = {{.*}}global i32 0

; y.ll: c_first (50) cannot be evaluated; at run time it stores 7 to a.early
; and c_late (200) stores 41 to a.late, so a.early ends 8 and a.late 42.
; Every constructor stays.
; Y: @llvm.global_ctors = appending global [4 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 50, ptr @c_first, ptr null }, { i32, ptr, ptr } { i32 101, ptr @a_early, ptr null }, { i32, ptr, ptr } { i32 200, ptr @c_late, ptr null }, { i32, ptr, ptr } { i32 300, ptr @a_late, ptr null }]
; Y: @a.early = {{.*}}global i32 0
; Y: @a.late = {{.*}}global i32 0

; classic.ll is unit a of x.ll alone, as its own pre-link GlobalOpt sees it:
; a_early fails, so a_late is not tried.
; CLASSIC: @llvm.global_ctors = appending global [2 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 101, ptr @a_early, ptr null }, { i32, ptr, ptr } { i32 300, ptr @a_late, ptr null }]
; CLASSIC: @a.late = {{.*}}global i32 0

;--- x.ll
@llvm.global_ctors = appending global [3 x { i32, ptr, ptr }] [
  { i32, ptr, ptr } { i32 101, ptr @a_early, ptr null },
  { i32, ptr, ptr } { i32 200, ptr @c_mid, ptr null },
  { i32, ptr, ptr } { i32 300, ptr @a_late, ptr null }]

@b = global i32 1, !static_init_unit !1
@a.early = global i32 0, !static_init_unit !0
@a.late = global i32 0, !static_init_unit !0

declare void @external()

define internal void @a_early() !static_init_unit !0 {
  %v = load i32, ptr @b
  store i32 %v, ptr @a.early
  ret void
}

define internal void @c_mid() !static_init_unit !2 {
  call void @external()
  store i32 41, ptr @a.late
  ret void
}

define internal void @a_late() !static_init_unit !0 {
  %v = load i32, ptr @a.late
  %w = add i32 %v, 1
  store i32 %w, ptr @a.late
  ret void
}

!0 = !{!"a.o"}
!1 = !{!"b.o"}
!2 = !{!"c.o"}

;--- y.ll
@llvm.global_ctors = appending global [4 x { i32, ptr, ptr }] [
  { i32, ptr, ptr } { i32 50, ptr @c_first, ptr null },
  { i32, ptr, ptr } { i32 101, ptr @a_early, ptr null },
  { i32, ptr, ptr } { i32 200, ptr @c_late, ptr null },
  { i32, ptr, ptr } { i32 300, ptr @a_late, ptr null }]

@a.early = global i32 0, !static_init_unit !0
@a.late = global i32 0, !static_init_unit !0

declare void @external()

define i32 @b_one() {
  ret i32 1
}

define internal void @c_first() !static_init_unit !2 {
  call void @external()
  store i32 7, ptr @a.early
  ret void
}

define internal void @a_early() !static_init_unit !0 {
  %v = call i32 @b_one()
  %o = load i32, ptr @a.early
  %s = add i32 %v, %o
  store i32 %s, ptr @a.early
  ret void
}

define internal void @c_late() !static_init_unit !2 {
  call void @external()
  store i32 41, ptr @a.late
  ret void
}

define internal void @a_late() !static_init_unit !0 {
  %v = load i32, ptr @a.late
  %w = add i32 %v, 1
  store i32 %w, ptr @a.late
  ret void
}

!0 = !{!"a.o"}
!2 = !{!"c.o"}

;--- classic.ll
@llvm.global_ctors = appending global [2 x { i32, ptr, ptr }] [
  { i32, ptr, ptr } { i32 101, ptr @a_early, ptr null },
  { i32, ptr, ptr } { i32 300, ptr @a_late, ptr null }]

@b = external global i32
@a.early = global i32 0
@a.late = global i32 0

define internal void @a_early() {
  %v = load i32, ptr @b
  store i32 %v, ptr @a.early
  ret void
}

define internal void @a_late() {
  %v = load i32, ptr @a.late
  %w = add i32 %v, 1
  store i32 %w, ptr @a.late
  ret void
}
