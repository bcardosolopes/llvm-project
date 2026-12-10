; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-opt -emit-bytecode | mlir-opt \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s

; An enumerator with an empty name, which LLVM stores as a null name.

; CHECK: !DIEnumerator(name: "", value: -2)
; CHECK: !DIEnumerator(name: "One", value: 1)

@e = global i32 0, !dbg !10

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}
!0 = distinct !DICompileUnit(language: DW_LANG_C, file: !1, enums: !3, globals: !9)
!1 = !DIFile(filename: "e.c", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !{!4}
!4 = !DICompositeType(tag: DW_TAG_enumeration_type, name: "E", file: !1, line: 1, baseType: !5, size: 32, elements: !6)
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!6 = !{!7, !8}
!7 = !DIEnumerator(name: "", value: -2)
!8 = !DIEnumerator(name: "One", value: 1)
!9 = !{!10}
!10 = !DIGlobalVariableExpression(var: !11, expr: !DIExpression())
!11 = distinct !DIGlobalVariable(name: "e", scope: !0, file: !1, line: 2, type: !4, isLocal: false, isDefinition: true)
