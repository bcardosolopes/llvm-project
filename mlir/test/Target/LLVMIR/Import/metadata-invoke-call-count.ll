; An invoke's single `!prof` weight, its execution count, survives the import
; and the export, and so does the i64 width of merged counts. An invoke's two
; weights stay its branch_weights.

; RUN: mlir-translate -import-llvm %s | FileCheck %s --check-prefix=MLIR
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s --check-prefix=LLVM

; MLIR-LABEL: llvm.func @f
; MLIR: llvm.invoke @g() to ^{{.*}} unwind ^{{.*}} {llvm.invoke_call_count = array<i32: 500>}
; MLIR: llvm.invoke @g() to ^{{.*}} unwind ^{{.*}} {llvm.invoke_call_count = array<i32: 190>, llvm.wide_branch_weights}
; MLIR: llvm.invoke @g() to ^{{.*}} unwind ^{{.*}} {branch_weights = array<i32: 10, 1>}

; LLVM: define void @f
; LLVM: invoke void @g()
; LLVM-NEXT: to label %{{.*}} unwind label %{{.*}}, !prof ![[C:[0-9]+]]
; LLVM: invoke void @g()
; LLVM-NEXT: to label %{{.*}} unwind label %{{.*}}, !prof ![[W:[0-9]+]]
; LLVM: invoke void @g()
; LLVM-NEXT: to label %{{.*}} unwind label %{{.*}}, !prof ![[B:[0-9]+]]
; LLVM-DAG: ![[C]] = !{!"branch_weights", i32 500}
; LLVM-DAG: ![[W]] = !{!"branch_weights", i64 190}
; LLVM-DAG: ![[B]] = !{!"branch_weights", i32 10, i32 1}

declare void @g()
declare i32 @__gxx_personality_v0(...)

define void @f() personality ptr @__gxx_personality_v0 {
entry:
  invoke void @g() to label %b1 unwind label %lp, !prof !0
b1:
  invoke void @g() to label %b2 unwind label %lp, !prof !1
b2:
  invoke void @g() to label %done unwind label %lp, !prof !2
done:
  ret void
lp:
  %l = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %l
}

!0 = !{!"branch_weights", i32 500}
!1 = !{!"branch_weights", i64 190}
!2 = !{!"branch_weights", i32 10, i32 1}
