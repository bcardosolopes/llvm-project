; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s

; The typedef U lies on three cycles, each through a class: its base type V's
; base type A has a member of type U, and B (U's scope) and C (V's scope)
; each have a method that returns U. The import starts at U, and neither
; typedef can break a cycle. Each time U is reached again, its replacement
; breaks the cycles it has met and then enters a class it has not: C through
; V, then B. So U is replaced four times. The types come back unchanged.

; CHECK-DAG: !DIGlobalVariable(name: "g", {{.*}}type: ![[U:[0-9]+]]
; CHECK-DAG: ![[U]] = !DIDerivedType(tag: DW_TAG_typedef, name: "U", scope: ![[B:[0-9]+]], {{.*}}baseType: ![[V:[0-9]+]])
; CHECK-DAG: ![[B]] = distinct !DICompositeType(tag: DW_TAG_class_type, name: "B", {{.*}}elements: ![[BELTS:[0-9]+]]
; CHECK-DAG: ![[BELTS]] = !{![[BM:[0-9]+]]}
; CHECK-DAG: ![[BM]] = !DISubprogram(name: "b", scope: ![[B]], {{.*}}type: ![[RU:[0-9]+]]
; CHECK-DAG: ![[RU]] = !DISubroutineType(types: ![[RUS:[0-9]+]])
; CHECK-DAG: ![[RUS]] = !{![[U]]}
; CHECK-DAG: ![[V]] = !DIDerivedType(tag: DW_TAG_typedef, name: "V", scope: ![[C:[0-9]+]], {{.*}}baseType: ![[A:[0-9]+]])
; CHECK-DAG: ![[C]] = distinct !DICompositeType(tag: DW_TAG_class_type, name: "C", {{.*}}elements: ![[CELTS:[0-9]+]]
; CHECK-DAG: ![[CELTS]] = !{![[CM:[0-9]+]]}
; CHECK-DAG: ![[CM]] = !DISubprogram(name: "c", scope: ![[C]], {{.*}}type: ![[RU]]
; CHECK-DAG: ![[A]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "A", {{.*}}elements: ![[AELTS:[0-9]+]]
; CHECK-DAG: ![[AELTS]] = !{![[AM:[0-9]+]]}
; CHECK-DAG: ![[AM]] = !DIDerivedType(tag: DW_TAG_member, name: "u", scope: ![[A]], {{.*}}baseType: ![[U]]

@g = global ptr null, !dbg !20

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!100}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !1, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !21)
!1 = !DIFile(filename: "t.cpp", directory: "/")
!3 = !DIDerivedType(tag: DW_TAG_typedef, name: "U", scope: !6, file: !1, line: 1, baseType: !30)
!30 = !DIDerivedType(tag: DW_TAG_typedef, name: "V", scope: !31, file: !1, line: 1, baseType: !4)
!4 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "A", file: !1, line: 2, size: 32, elements: !5, identifier: "_ZTS1A")
!5 = !{!10}
!10 = !DIDerivedType(tag: DW_TAG_member, name: "u", scope: !4, file: !1, line: 3, baseType: !3, size: 32)
!6 = distinct !DICompositeType(tag: DW_TAG_class_type, name: "B", file: !1, line: 4, size: 8, elements: !7, identifier: "_ZTS1B")
!7 = !{!8}
!8 = !DISubprogram(name: "b", scope: !6, file: !1, line: 5, type: !9, spFlags: DISPFlagOptimized)
!9 = !DISubroutineType(types: !11)
!11 = !{!3}
!31 = distinct !DICompositeType(tag: DW_TAG_class_type, name: "C", file: !1, line: 6, size: 8, elements: !32, identifier: "_ZTS1C")
!32 = !{!33}
!33 = !DISubprogram(name: "c", scope: !31, file: !1, line: 7, type: !9, spFlags: DISPFlagOptimized)
!20 = !DIGlobalVariableExpression(var: !22, expr: !DIExpression())
!21 = !{!20}
!22 = distinct !DIGlobalVariable(name: "g", scope: !0, file: !1, line: 8, type: !3, isLocal: false, isDefinition: true)
!100 = !{i32 2, !"Debug Info Version", i32 3}
