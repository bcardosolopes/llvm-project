; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s

; Any DIType is an LLVM scope, so a derived type's scope can be a basic type,
; which is not a scope in MLIR: the derived type imports without it.

; CHECK: !DIDerivedType(tag: DW_TAG_typedef, name: "T", file: ![[F:[0-9]+]], line: 3, baseType: ![[INT:[0-9]+]])
; CHECK: ![[INT]] = !DIBasicType(name: "int"

@t = global i32 0, !dbg !10

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}
!0 = distinct !DICompileUnit(language: DW_LANG_C, file: !1, globals: !9)
!1 = !DIFile(filename: "t.c", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!6 = !DIDerivedType(tag: DW_TAG_typedef, name: "T", scope: !5, file: !1, line: 3, baseType: !5)
!9 = !{!10}
!10 = !DIGlobalVariableExpression(var: !11, expr: !DIExpression())
!11 = distinct !DIGlobalVariable(name: "t", scope: !0, file: !1, line: 4, type: !6, isLocal: false, isDefinition: true)
