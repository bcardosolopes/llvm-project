; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | mlir-opt -emit-bytecode | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s

; A distinct type in a cycle is imported in two forms: the enumeration in class
; C is reached inside C's cycle, where its scope is C's recursive
; self-reference, and from the function's type, where it is C in full. LLVM
; does not merge distinct nodes, so only the id both forms carry makes the
; export write the enumeration once.

; CHECK: distinct !DICompositeType(tag: DW_TAG_enumeration_type, name: "Inner"
; CHECK-NOT: name: "Inner"

define void @_ZN1C1fENS_5InnerE(ptr %this, i32 %e) !dbg !4 {
  ret void
}

!llvm.module.flags = !{!0}
!llvm.dbg.cu = !{!1}

!0 = !{i32 2, !"Debug Info Version", i32 3}
!1 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !2, isOptimized: true, emissionKind: FullDebug)
!2 = !DIFile(filename: "composite-id.cpp", directory: "/src")
!3 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!4 = distinct !DISubprogram(name: "f", scope: !5, file: !2, line: 4, type: !8, spFlags: DISPFlagDefinition, unit: !1, declaration: !11)
!5 = distinct !DICompositeType(tag: DW_TAG_class_type, name: "C", file: !2, line: 1, size: 8, elements: !6)
!6 = !{!7, !11}
!7 = distinct !DICompositeType(tag: DW_TAG_enumeration_type, name: "Inner", scope: !5, file: !2, line: 2, baseType: !3, size: 32, elements: !12)
!8 = !DISubroutineType(types: !9)
!9 = !{null, !10, !7}
!10 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !5, size: 64, flags: DIFlagArtificial | DIFlagObjectPointer)
!11 = !DISubprogram(name: "f", scope: !5, file: !2, line: 3, type: !8, spFlags: 0)
!12 = !{!13}
!13 = !DIEnumerator(name: "X", value: 0)
