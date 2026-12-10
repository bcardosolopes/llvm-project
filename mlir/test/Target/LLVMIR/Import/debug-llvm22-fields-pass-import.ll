; RUN: mlir-translate -import-llvm -pass-import -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s
; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck --check-prefix=DEFAULT %s
; The same through MLIR bytecode, which keeps the fields too.
; RUN: mlir-translate -import-llvm -pass-import -mlir-print-debuginfo %s \
; RUN:   | mlir-opt -emit-bytecode | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s
; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | mlir-opt -emit-bytecode | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck --check-prefix=DEFAULT %s

; The debug-info fields LLVM 22 adds survive a round trip with the pass
; import: a label's column, artificial flag and coroutine suspend index, and
; an enumeration's kind. Without the pass import they are dropped, as before.

define void @f(i32 %x) !dbg !10 {
entry:
    #dbg_label(!20, !24)
    #dbg_label(!21, !24)
  ret void, !dbg !24
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !1, producer: "clang", isOptimized: true, emissionKind: FullDebug, enums: !3)
!1 = !DIFile(filename: "a.cpp", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !{!4}
!4 = !DICompositeType(tag: DW_TAG_enumeration_type, name: "E", file: !1, line: 3, baseType: !5, size: 32, elements: !6, identifier: "_ZTS1E", enumKind: DW_APPLE_ENUM_KIND_Closed)
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!6 = !{!7}
!7 = !DIEnumerator(name: "A", value: 0)
!10 = distinct !DISubprogram(name: "f", scope: !1, file: !1, line: 5, type: !11, scopeLine: 5, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!11 = !DISubroutineType(types: !12)
!12 = !{null, !5}
!20 = !DILabel(scope: !10, name: "done", file: !1, line: 7, column: 3)
!21 = !DILabel(scope: !10, name: "__coro_resume_0", file: !1, line: 8, column: 5, isArtificial: true, coroSuspendIdx: 0)
!24 = !DILocation(line: 7, column: 3, scope: !10)

; CHECK-DAG: !DICompositeType(tag: DW_TAG_enumeration_type, name: "E",{{.*}}enumKind: DW_APPLE_ENUM_KIND_Closed)
; CHECK-DAG: !DILabel(scope: !{{[0-9]+}}, name: "done", file: !{{[0-9]+}}, line: 7, column: 3)
; CHECK-DAG: !DILabel(scope: !{{[0-9]+}}, name: "__coro_resume_0", file: !{{[0-9]+}}, line: 8, column: 5, isArtificial: true, coroSuspendIdx: 0)

; DEFAULT-NOT: enumKind
; DEFAULT-DAG: !DILabel(scope: !{{[0-9]+}}, name: "done", file: !{{[0-9]+}}, line: 7)
; DEFAULT-DAG: !DILabel(scope: !{{[0-9]+}}, name: "__coro_resume_0", file: !{{[0-9]+}}, line: 8)
