; RUN: mlir-translate -import-llvm %s | FileCheck %s --check-prefix=IMPORT
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir | FileCheck %s

; Clang writes `llvm.loop.isvectorized` without a value into
; `llvm.loop.vectorize.followup_all`, and the loop vectorizer copies the
; followup's properties into the vectorized loop's own node. LLVM reads the
; valueless node as true. The import used to reject it and drop the whole
; `!llvm.loop` node, the loop's `unroll.disable` with it.

; IMPORT: #[[$UNROLL:.+]] = #llvm.loop_unroll<disable = true>
; IMPORT: #[[$LOOP:.+]] = #llvm.loop_annotation<unroll = #[[$UNROLL]], mustProgress = true, isVectorized = true, {{.*}}>
; IMPORT-LABEL: @pragma_vectorized
; IMPORT: llvm.cond_br {{.*}}loop_annotation = #[[$LOOP]]}
define void @pragma_vectorized(i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %i.next = add i64 %i, 4
  %c = icmp eq i64 %i.next, %n
  br i1 %c, label %exit, label %loop, !llvm.loop !0
exit:
  ret void
}

; CHECK-LABEL: define void @pragma_vectorized(
; CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !llvm.loop ![[LOOP:[0-9]+]]
; CHECK-DAG: ![[LOOP]] = distinct !{![[LOOP]], ![[MP:[0-9]+]], ![[ISVEC:[0-9]+]], ![[UD:[0-9]+]]}
; CHECK-DAG: ![[MP]] = !{!"llvm.loop.mustprogress"}
; CHECK-DAG: ![[ISVEC]] = !{!"llvm.loop.isvectorized"{{.*}}}
; CHECK-DAG: ![[UD]] = !{!"llvm.loop.unroll.disable"}

!0 = distinct !{!0, !1, !2, !3}
!1 = !{!"llvm.loop.mustprogress"}
!2 = !{!"llvm.loop.isvectorized"}
!3 = !{!"llvm.loop.unroll.disable"}
