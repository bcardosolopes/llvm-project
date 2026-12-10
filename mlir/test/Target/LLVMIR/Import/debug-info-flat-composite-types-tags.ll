; RUN: mlir-translate -import-llvm -flat-composite-types -mlir-print-debuginfo %s \
; RUN:   | mlir-opt -emit-bytecode | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s

; A class that another unit declares or defines as a struct carries the same
; ODR identifier, yet LTO's ODR type uniquing keeps a copy whose tag differs
; as a type of its own. Flat composite types keep each tag's copy, both of a
; definition and of a declaration.

; CHECK-DAG: !DIGlobalVariable(name: "gs",{{.*}}type: ![[SS:[0-9]+]]
; CHECK-DAG: ![[SS]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "S",{{.*}}identifier: "_ZTS1S")
; CHECK-DAG: !DIGlobalVariable(name: "gc",{{.*}}type: ![[SC:[0-9]+]]
; CHECK-DAG: ![[SC]] = distinct !DICompositeType(tag: DW_TAG_class_type, name: "S",{{.*}}identifier: "_ZTS1S")
; CHECK-DAG: !DIGlobalVariable(name: "ps",{{.*}}type: ![[PS:[0-9]+]]
; CHECK-DAG: ![[PS]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[NS:[0-9]+]]
; CHECK-DAG: ![[NS]] = !DICompositeType(tag: DW_TAG_structure_type, name: "N",{{.*}}flags: DIFlagFwdDecl, identifier: "_ZTS1N")
; CHECK-DAG: !DIGlobalVariable(name: "pc",{{.*}}type: ![[PC:[0-9]+]]
; CHECK-DAG: ![[PC]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[NC:[0-9]+]]
; CHECK-DAG: ![[NC]] = !DICompositeType(tag: DW_TAG_class_type, name: "N",{{.*}}flags: DIFlagFwdDecl, identifier: "_ZTS1N")

@gs = global i32 0, !dbg !10
@gc = global i32 0, !dbg !12
@ps = global ptr null, !dbg !14
@pc = global ptr null, !dbg !16

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !1, emissionKind: FullDebug, globals: !3)
!1 = !DIFile(filename: "s.cpp", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !{!10, !12, !14, !16}

!10 = !DIGlobalVariableExpression(var: !11, expr: !DIExpression())
!11 = distinct !DIGlobalVariable(name: "gs", scope: !0, file: !1, line: 10, type: !20, isLocal: false, isDefinition: true)
!12 = !DIGlobalVariableExpression(var: !13, expr: !DIExpression())
!13 = distinct !DIGlobalVariable(name: "gc", scope: !0, file: !1, line: 11, type: !21, isLocal: false, isDefinition: true)
!14 = !DIGlobalVariableExpression(var: !15, expr: !DIExpression())
!15 = distinct !DIGlobalVariable(name: "ps", scope: !0, file: !1, line: 12, type: !24, isLocal: false, isDefinition: true)
!16 = !DIGlobalVariableExpression(var: !17, expr: !DIExpression())
!17 = distinct !DIGlobalVariable(name: "pc", scope: !0, file: !1, line: 13, type: !25, isLocal: false, isDefinition: true)

!20 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "S", file: !1, line: 1, size: 32, identifier: "_ZTS1S")
!21 = distinct !DICompositeType(tag: DW_TAG_class_type, name: "S", file: !1, line: 2, size: 32, identifier: "_ZTS1S")
!22 = !DICompositeType(tag: DW_TAG_structure_type, name: "N", file: !1, line: 3, flags: DIFlagFwdDecl, identifier: "_ZTS1N")
!23 = !DICompositeType(tag: DW_TAG_class_type, name: "N", file: !1, line: 4, flags: DIFlagFwdDecl, identifier: "_ZTS1N")
!24 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !22, size: 64)
!25 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !23, size: 64)
