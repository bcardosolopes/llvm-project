; RUN: mlir-translate -import-llvm -pass-import -mlir-print-debuginfo %s \
; RUN:   | FileCheck %s
; RUN: mlir-translate -import-llvm -pass-import -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck --check-prefix=EXPORT %s
; Without -pass-import, as upstream's import.
; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | FileCheck --check-prefix=DEFAULT %s
; DEFAULT-NOT: llvm.dbg.unlisted

; A variable whose debug expressions no compile unit lists (as GlobalOpt
; leaves the parts of a variable it splits) is marked, and the export does not
; add its expressions to the unit's globals.

; CHECK: llvm.mlir.global internal @listed
; CHECK-NOT: llvm.dbg.unlisted
; CHECK: llvm.mlir.global internal @unlisted
; CHECK-SAME: llvm.dbg.unlisted

; EXPORT: @listed = internal global i32 0, !dbg ![[LISTED:[0-9]+]]
; EXPORT: @unlisted = internal global i32 0, !dbg ![[UNLISTED:[0-9]+]]
; EXPORT: !DICompileUnit({{.*}}globals: ![[GLOBALS:[0-9]+]]
; EXPORT: ![[GLOBALS]] = !{![[LISTED]]}

@listed = internal global i32 0, !dbg !5
@unlisted = internal global i32 0, !dbg !8

!llvm.dbg.cu = !{!1}
!llvm.module.flags = !{!0}

!0 = !{i32 2, !"Debug Info Version", i32 3}
!1 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !2, isOptimized: true, emissionKind: FullDebug, globals: !3)
!2 = !DIFile(filename: "t.cpp", directory: "/src")
!3 = !{!5}
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = !DIGlobalVariableExpression(var: !6, expr: !DIExpression())
!6 = distinct !DIGlobalVariable(name: "listed", scope: !1, file: !2, line: 1, type: !4, isLocal: true, isDefinition: true)
!8 = !DIGlobalVariableExpression(var: !9, expr: !DIExpression())
!9 = distinct !DIGlobalVariable(name: "split", scope: !1, file: !2, line: 2, type: !4, isLocal: true, isDefinition: true)
