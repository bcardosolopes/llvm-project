; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s

; A loop's start and end locations are translated with the loop's scope,
; instructions with their own; both reach the same inlined call site, which
; stays one distinct DILocation.

; CHECK: call void @f(), !dbg ![[CALL:[0-9]+]]
; CHECK: br i1 %{{.*}}, !dbg ![[CALL]], !llvm.loop ![[LOOP:[0-9]+]]
; CHECK-DAG: ![[CALL]] = !DILocation(line: 3, column: 26, scope: ![[BLOCK:[0-9]+]], inlinedAt: ![[SITE:[0-9]+]])
; CHECK-DAG: ![[SITE]] = distinct !DILocation(line: 7, column: 39,
; CHECK-DAG: ![[LOOP]] = distinct !{![[LOOP]], ![[START:[0-9]+]], ![[END:[0-9]+]]}
; CHECK-DAG: ![[START]] = !DILocation(line: 3, column: 3, scope: ![[BLOCK]], inlinedAt: ![[SITE]])
; CHECK-DAG: ![[END]] = !DILocation(line: 4, column: 13, scope: ![[BLOCK]], inlinedAt: ![[SITE]])
; CHECK-NOT: distinct !DILocation(line: 7, column: 39

define void @run(i1 %c) !dbg !11 {
entry:
  br label %loop, !dbg !33
loop:
  call void @f(), !dbg !34
  br i1 %c, label %loop, label %exit, !dbg !34, !llvm.loop !41
exit:
  ret void, !dbg !47
}

declare void @f()

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}
!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !1, isOptimized: true, emissionKind: FullDebug)
!1 = !DIFile(filename: "lib.cpp", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!11 = distinct !DISubprogram(name: "run", scope: !1, file: !1, line: 7, type: !12, spFlags: DISPFlagDefinition, unit: !0)
!12 = !DISubroutineType(types: !13)
!13 = !{null}
!22 = distinct !DISubprogram(name: "sum", scope: !1, file: !1, line: 1, type: !12, spFlags: DISPFlagLocalToUnit | DISPFlagDefinition, unit: !0)
!27 = distinct !DILexicalBlock(scope: !22, file: !1, line: 3, column: 3)
!29 = distinct !DILocation(line: 7, column: 39, scope: !11)
!33 = !DILocation(line: 3, column: 3, scope: !27, inlinedAt: !29)
!34 = !DILocation(line: 3, column: 26, scope: !27, inlinedAt: !29)
!41 = distinct !{!41, !33, !42}
!42 = !DILocation(line: 4, column: 13, scope: !27, inlinedAt: !29)
!47 = !DILocation(line: 7, column: 49, scope: !11)
