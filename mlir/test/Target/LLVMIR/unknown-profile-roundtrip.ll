; LLVM 22 marks the profile of a branch, select or function that a pass made
; without knowing its weights as explicitly unknown: `!prof !{!"unknown",
; !"<pass>"}`. The import keeps the pass's name as the op's
; `llvm.unknown_prof` attribute and the export writes the node back, so the
; marker survives LLVM IR -> LLVM dialect -> LLVM IR and further round trips.

; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir | FileCheck %s
; RUN: mlir-translate -import-llvm %s | FileCheck %s --check-prefix=IMPORT

; Fixed point: pass 1 and pass 2 must be byte-identical.
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir > %t.pass1.ll
; RUN: mlir-translate -import-llvm %t.pass1.ll | mlir-translate -mlir-to-llvmir > %t.pass2.ll
; RUN: diff %t.pass1.ll %t.pass2.ll

target triple = "aarch64-none-linux-android21"

; IMPORT-LABEL: llvm.func @unknown_select
; IMPORT: llvm.select {{.*}} {llvm.unknown_prof = "memcpyopt"}
; CHECK-LABEL: define i64 @unknown_select(
; CHECK: select i1 %{{.*}}, i64 0, i64 %{{.*}}, !prof ![[$MEMCPYOPT:[0-9]+]]
define i64 @unknown_select(i1 %c, i64 %a) !prof !0 {
  %s = select i1 %c, i64 0, i64 %a, !prof !1
  ret i64 %s
}

; IMPORT-LABEL: llvm.func @unknown_branch
; IMPORT: llvm.cond_br {{.*}} {llvm.unknown_prof = "simplifycfg"}
; IMPORT: llvm.switch
; IMPORT: ] {llvm.unknown_prof = "simple-loop-unswitch"}
; CHECK-LABEL: define i32 @unknown_branch(
; CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !prof ![[$SIMPLIFYCFG:[0-9]+]]
; CHECK: switch i32 %{{.*}}, label %{{.*}} [
; CHECK: ], !prof ![[$UNSWITCH:[0-9]+]]
define i32 @unknown_branch(i1 %c, i32 %x) !prof !0 {
  br i1 %c, label %t, label %f, !prof !2
t:
  switch i32 %x, label %f [
    i32 1, label %t2
  ], !prof !3
t2:
  ret i32 1
f:
  ret i32 0
}

; A function whose entry count its maker did not know.
; IMPORT-LABEL: llvm.func @unknown_entry
; IMPORT-SAME: llvm.unknown_prof = "wholeprogramdevirt"
; CHECK-LABEL: define void @unknown_entry(
; CHECK-SAME: !prof ![[$WPD:[0-9]+]]
define void @unknown_entry() !prof !4 {
  ret void
}

!0 = !{!"function_entry_count", i64 100}
!1 = !{!"unknown", !"memcpyopt"}
!2 = !{!"unknown", !"simplifycfg"}
!3 = !{!"unknown", !"simple-loop-unswitch"}
!4 = !{!"unknown", !"wholeprogramdevirt"}

; CHECK-DAG: ![[$MEMCPYOPT]] = !{!"unknown", !"memcpyopt"}
; CHECK-DAG: ![[$SIMPLIFYCFG]] = !{!"unknown", !"simplifycfg"}
; CHECK-DAG: ![[$UNSWITCH]] = !{!"unknown", !"simple-loop-unswitch"}
; CHECK-DAG: ![[$WPD]] = !{!"unknown", !"wholeprogramdevirt"}
