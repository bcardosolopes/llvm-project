; RUN: mlir-translate -import-llvm %s | FileCheck %s --check-prefix=IMPORT
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir | FileCheck %s

; LLVM's loop vectorizer, unroller and peeler record a profiled loop's trip
; count as `llvm.loop.estimated_trip_count`. An unknown property used to drop
; the whole `!llvm.loop` node, `isvectorized` and the unroll hints with it, so
; the next optimization pipeline vectorized and unrolled the loop again.

; IMPORT: #[[$VEC:.+]] = #llvm.loop_annotation<unroll = #{{.*}}, mustProgress = true, isVectorized = true, {{.*}}estimatedTripCount = 12 : i32>
; IMPORT: #[[$REM:.+]] = #llvm.loop_annotation<unroll = #{{.*}}, {{.*}}estimatedTripCount = 4 : i32>

; IMPORT-LABEL: @vectorized
; IMPORT: llvm.cond_br {{.*}}loop_annotation = #[[$VEC]]}
; IMPORT: llvm.cond_br {{.*}}loop_annotation = #[[$REM]]}
define void @vectorized(i64 %n) {
entry:
  br label %vector.body
vector.body:
  %i = phi i64 [ 0, %entry ], [ %i.next, %vector.body ]
  %i.next = add i64 %i, 4
  %c = icmp eq i64 %i.next, %n
  br i1 %c, label %scalar, label %vector.body, !llvm.loop !0
scalar:
  %j = phi i64 [ %i.next, %vector.body ], [ %j.next, %scalar ]
  %j.next = add i64 %j, 1
  %d = icmp eq i64 %j.next, %n
  br i1 %d, label %exit, label %scalar, !llvm.loop !5
exit:
  ret void
}

; CHECK-LABEL: define void @vectorized(
; CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !llvm.loop ![[VEC:[0-9]+]]
; CHECK: br i1 %{{.*}}, label %{{.*}}, label %{{.*}}, !llvm.loop ![[REM:[0-9]+]]
; CHECK-DAG: ![[VEC]] = distinct !{![[VEC]], ![[MP:[0-9]+]], ![[ISVEC:[0-9]+]], ![[RT:[0-9]+]], ![[TC12:[0-9]+]]}
; CHECK-DAG: ![[MP]] = !{!"llvm.loop.mustprogress"}
; CHECK-DAG: ![[ISVEC]] = !{!"llvm.loop.isvectorized"{{.*}}}
; CHECK-DAG: ![[RT]] = !{!"llvm.loop.unroll.runtime.disable"{{.*}}}
; CHECK-DAG: ![[TC12]] = !{!"llvm.loop.estimated_trip_count", i32 12}
; CHECK-DAG: ![[REM]] = distinct !{![[REM]], ![[UD:[0-9]+]], ![[TC4:[0-9]+]]}
; CHECK-DAG: ![[UD]] = !{!"llvm.loop.unroll.disable"}
; CHECK-DAG: ![[TC4]] = !{!"llvm.loop.estimated_trip_count", i32 4}

!0 = distinct !{!0, !1, !2, !3, !4}
!1 = !{!"llvm.loop.mustprogress"}
!2 = !{!"llvm.loop.isvectorized", i32 1}
!3 = !{!"llvm.loop.unroll.runtime.disable"}
!4 = !{!"llvm.loop.estimated_trip_count", i32 12}
!5 = distinct !{!5, !6, !7}
!6 = !{!"llvm.loop.unroll.disable"}
!7 = !{!"llvm.loop.estimated_trip_count", i32 4}
