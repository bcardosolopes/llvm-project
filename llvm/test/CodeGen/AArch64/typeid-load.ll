; llvm.typeid.load produces the same machine code as the plain load it marks.
; RUN: llc -mtriple=aarch64-linux-android -O2 < %s > %t.marked.s
; RUN: llc -mtriple=aarch64-linux-android -O2 < %S/Inputs/typeid-load-plain.ll > %t.plain.s
; RUN: diff %t.marked.s %t.plain.s
; RUN: llc -mtriple=aarch64-linux-android -O0 < %s > %t.marked0.s
; RUN: llc -mtriple=aarch64-linux-android -O0 < %S/Inputs/typeid-load-plain.ll > %t.plain0.s
; RUN: diff %t.marked0.s %t.plain0.s
; RUN: FileCheck %s < %t.marked.s

; CHECK-LABEL: absolute:
; CHECK:         ldur x0, [x0, #-8]
; CHECK-LABEL: relative:
; CHECK:         ldursw x8, [x0, #-4]
; CHECK:         ldr x0, [x0, x8]

define ptr @absolute(ptr %vtable) {
  %ti = call ptr @llvm.typeid.load(ptr %vtable, metadata !"_ZTS1A", i1 false)
  ret ptr %ti
}

define ptr @relative(ptr %vtable) {
  %ti = call ptr @llvm.typeid.load(ptr %vtable, metadata !"_ZTS1A", i1 true)
  ret ptr %ti
}

; The name of a typeid's operand from a polymorphic class, as Clang emits it.
define i1 @same_dynamic_type(ptr %a, ptr %b) {
  %va = load ptr, ptr %a, align 8
  %ta = call ptr @llvm.typeid.load(ptr %va, metadata !"_ZTS1A", i1 false)
  %vb = load ptr, ptr %b, align 8
  %tb = call ptr @llvm.typeid.load(ptr %vb, metadata !"_ZTS1A", i1 false)
  %c = icmp eq ptr %ta, %tb
  ret i1 %c
}

declare ptr @llvm.typeid.load(ptr, metadata, i1 immarg)
