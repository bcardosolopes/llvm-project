; The CSProfileSummary module flag (the context-sensitive profile's summary)
; is kept only with -mlir-import-cs-profile-summary or the pass import;
; otherwise it is dropped, as upstream's import drops it.

; RUN: mlir-translate -import-llvm %s 2>/dev/null \
; RUN:   | FileCheck %s --check-prefix=DROP
; RUN: mlir-translate -import-llvm -mlir-import-cs-profile-summary %s \
; RUN:   | FileCheck %s --check-prefix=KEEP
; RUN: mlir-translate -import-llvm -pass-import %s \
; RUN:   | FileCheck %s --check-prefix=KEEP
; RUN: mlir-translate -import-llvm -pass-import %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s --check-prefix=EXPORT

; DROP: llvm.module_flags [#llvm.mlir.module_flag<error, "ProfileSummary",
; DROP-NOT: CSProfileSummary

; KEEP: llvm.module_flags [#llvm.mlir.module_flag<error, "ProfileSummary",
; KEEP-SAME: #llvm.mlir.module_flag<error, "CSProfileSummary",
; KEEP-SAME: #llvm.profile_summary<format = CSInstrProf, total_count = 100,

; EXPORT: !{i32 1, !"CSProfileSummary", ![[CS:[0-9]+]]}
; EXPORT: ![[CS]] = !{![[FMT:[0-9]+]],
; EXPORT: ![[FMT]] = !{!"ProfileFormat", !"CSInstrProf"}

!llvm.module.flags = !{!0, !10}

!0 = !{i32 1, !"ProfileSummary", !1}
!1 = !{!2, !3, !4, !5, !6, !7, !8, !9}
!2 = !{!"ProfileFormat", !"InstrProf"}
!3 = !{!"TotalCount", i64 263646}
!4 = !{!"MaxCount", i64 86427}
!5 = !{!"MaxInternalCount", i64 86427}
!6 = !{!"MaxFunctionCount", i64 4691}
!7 = !{!"NumCounts", i64 3712}
!8 = !{!"NumFunctions", i64 796}
!9 = !{!"DetailedSummary", !20}
!10 = !{i32 1, !"CSProfileSummary", !11}
!11 = !{!12, !13, !14, !15, !16, !17, !18, !19}
!12 = !{!"ProfileFormat", !"CSInstrProf"}
!13 = !{!"TotalCount", i64 100}
!14 = !{!"MaxCount", i64 50}
!15 = !{!"MaxInternalCount", i64 50}
!16 = !{!"MaxFunctionCount", i64 40}
!17 = !{!"NumCounts", i64 10}
!18 = !{!"NumFunctions", i64 5}
!19 = !{!"DetailedSummary", !20}
!20 = !{!21}
!21 = !{i32 10000, i64 50, i32 1}
