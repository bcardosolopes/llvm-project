; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s

; A cycle of base types made only of derived types has no composite type or
; subprogram whose `rec_self` attribute could break it: each type on the
; cycle imports without its base type. The pointer to itself is reached only
; through the definition's declaration.

; CHECK-DAG: !DISubprogram(name: "f", {{.*}}declaration: ![[DECL:[0-9]+]]
; CHECK-DAG: ![[DECL]] = !DISubprogram(name: "f", {{.*}}type: ![[DECLTY:[0-9]+]]
; CHECK-DAG: ![[DECLTY]] = !DISubroutineType(types: ![[DECLTYS:[0-9]+]])
; CHECK-DAG: ![[DECLTYS]] = !{null, ![[P:[0-9]+]]}
; CHECK-DAG: ![[P]] = !DIDerivedType(tag: DW_TAG_pointer_type, name: "P", baseType: null, size: 64)
; CHECK-DAG: !DISubprogram(name: "g", {{.*}}type: ![[GTY:[0-9]+]]
; CHECK-DAG: ![[GTY]] = !DISubroutineType(types: ![[GTYS:[0-9]+]])
; CHECK-DAG: ![[GTYS]] = !{null, ![[A:[0-9]+]], ![[B:[0-9]+]]}
; CHECK-DAG: ![[A]] = !DIDerivedType(tag: DW_TAG_pointer_type, name: "A", baseType: null, size: 64)
; CHECK-DAG: ![[B]] = !DIDerivedType(tag: DW_TAG_const_type, name: "B", baseType: null)

define void @f() !dbg !3 {
  ret void, !dbg !20
}

define void @g() !dbg !11 {
  ret void, !dbg !21
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!9}
!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !1, isOptimized: true, emissionKind: FullDebug)
!1 = !DIFile(filename: "t.cpp", directory: "/")
!3 = distinct !DISubprogram(name: "f", scope: !1, file: !1, line: 1, type: !4, spFlags: DISPFlagDefinition, unit: !0, declaration: !6)
!4 = !DISubroutineType(types: !5)
!5 = !{null}
!6 = !DISubprogram(name: "f", scope: !1, file: !1, line: 1, type: !7, spFlags: 0)
!7 = !DISubroutineType(types: !8)
!8 = !{null, !10}
!9 = !{i32 2, !"Debug Info Version", i32 3}
!10 = !DIDerivedType(tag: DW_TAG_pointer_type, name: "P", baseType: !10, size: 64)
!11 = distinct !DISubprogram(name: "g", scope: !1, file: !1, line: 2, type: !12, spFlags: DISPFlagDefinition, unit: !0)
!12 = !DISubroutineType(types: !13)
!13 = !{null, !14, !15}
!14 = !DIDerivedType(tag: DW_TAG_pointer_type, name: "A", baseType: !15, size: 64)
!15 = !DIDerivedType(tag: DW_TAG_const_type, name: "B", baseType: !14)
!20 = !DILocation(line: 1, scope: !3)
!21 = !DILocation(line: 2, scope: !11)
