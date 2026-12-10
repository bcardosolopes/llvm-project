; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir > %t.ll
; RUN: FileCheck %s < %t.ll
; RUN: FileCheck --check-prefix=COUNT %s < %t.ll

; The subprogram retains `x`, whose scope is a lexical block inside that
; subprogram, so the import reaches the block twice: inside the cycle
; subprogram -> retainedNodes -> `x` -> block -> subprogram, with a recursive
; self-reference as its scope, and again from the record, with the full
; subprogram. Both must come back as one block, or `x` and its record would
; name different scopes.

; CHECK: define void @_ZN1S1fEv()
; CHECK: #dbg_value(i32 1, ![[X:[0-9]+]], !DIExpression(), ![[LOC:[0-9]+]])
; CHECK: ![[X]] = !DILocalVariable(name: "x", scope: ![[BLOCK:[0-9]+]]
; CHECK: ![[BLOCK]] = distinct !DILexicalBlock(
; CHECK: ![[LOC]] = !DILocation(line: 5, column: 3, scope: ![[BLOCK]])
; CHECK-NOT: DILexicalBlock(

; COUNT-COUNT-1: DILexicalBlock(
; COUNT-NOT:     DILexicalBlock(

define void @_ZN1S1fEv() !dbg !6 {
  call void @llvm.dbg.value(metadata i32 1, metadata !9, metadata !DIExpression()), !dbg !11
  ret void, !dbg !11
}

declare void @llvm.dbg.value(metadata, metadata, metadata)

!llvm.module.flags = !{!0}
!llvm.dbg.cu = !{!1}

!0 = !{i32 2, !"Debug Info Version", i32 3}
!1 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !2, emissionKind: FullDebug)
!2 = !DIFile(filename: "member.cpp", directory: "")
!3 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "S", file: !2, size: 8, elements: !4, identifier: "_ZTS1S")
!4 = !{!5}
!5 = !DISubprogram(name: "f", linkageName: "_ZN1S1fEv", scope: !3, file: !2, line: 2, spFlags: 0)
!6 = distinct !DISubprogram(name: "f", linkageName: "_ZN1S1fEv", scope: !3, file: !2, line: 4, spFlags: DISPFlagDefinition, unit: !1, declaration: !5, retainedNodes: !7)
!7 = !{!9}
!8 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!9 = !DILocalVariable(name: "x", scope: !10, file: !2, line: 5, type: !8)
!10 = distinct !DILexicalBlock(scope: !6, file: !2, line: 5, column: 3)
!11 = !DILocation(line: 5, column: 3, scope: !10)
