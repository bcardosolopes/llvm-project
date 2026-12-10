; RUN: mlir-translate -import-llvm -flat-composite-types -mlir-print-debuginfo %s \
; RUN:   | mlir-opt -emit-bytecode | mlir-translate -mlir-to-llvmir -o %t.ll
; RUN: FileCheck %s < %t.ll
; RUN: grep -c 'name: "D"' %t.ll | FileCheck --check-prefix=ONE %s
; RUN: grep -c 'distinct !DISubprogram(name: "h"' %t.ll \
; RUN:   | FileCheck --check-prefix=ONE %s

; Flat composite types through the cases that resolve one type's entry while
; another's translation is in progress: two classes that point at each other,
; and a type scoped to a subprogram, reached from the subprogram's retained
; local variable. A module with two definitions under one identifier keeps the
; first entry for it.

; Each class is one node, and each pointer names the other class's node.
; CHECK-DAG: ![[A:[0-9]+]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "A", {{.*}}elements: ![[AELTS:[0-9]+]], identifier: "_ZTS1A")
; CHECK-DAG: ![[B:[0-9]+]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "B", {{.*}}elements: ![[BELTS:[0-9]+]], identifier: "_ZTS1B")
; CHECK-DAG: ![[AELTS]] = !{![[AB:[0-9]+]]}
; CHECK-DAG: ![[AB]] = !DIDerivedType(tag: DW_TAG_member, name: "b", scope: ![[A]], {{.*}}baseType: ![[BPTR:[0-9]+]]
; CHECK-DAG: ![[BPTR]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[B]], size: 64)
; CHECK-DAG: ![[BELTS]] = !{![[BA:[0-9]+]]}
; CHECK-DAG: ![[BA]] = !DIDerivedType(tag: DW_TAG_member, name: "a", scope: ![[B]], {{.*}}baseType: ![[APTR:[0-9]+]]
; CHECK-DAG: ![[APTR]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[A]], size: 64)

; The first definition of D stands for both.
; CHECK-DAG: !DICompositeType(tag: DW_TAG_structure_type, name: "D", file: !{{[0-9]+}}, line: 20,

; One subprogram node, whose retained variable's type is scoped to it.
; CHECK-DAG: ![[H:[0-9]+]] = distinct !DISubprogram(name: "h", {{.*}}retainedNodes: ![[RET:[0-9]+]])
; CHECK-DAG: ![[RET]] = !{![[LOCAL:[0-9]+]]}
; CHECK-DAG: ![[LOCAL]] = !DILocalVariable(name: "l", scope: ![[H]], {{.*}}type: ![[LT:[0-9]+]])
; CHECK-DAG: ![[LT]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "L", scope: ![[H]],

; ONE: {{^}}1{{$}}

@ga = global ptr null, !dbg !30
@gd1 = global i32 0, !dbg !40
@gd2 = global i32 0, !dbg !42

define void @h() !dbg !50 {
  ret void, !dbg !55
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !1, emissionKind: FullDebug, globals: !3)
!1 = !DIFile(filename: "c.cpp", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !{!30, !40, !42}

!10 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "A", file: !1, line: 1, size: 64, elements: !11, identifier: "_ZTS1A")
!11 = !{!12}
!12 = !DIDerivedType(tag: DW_TAG_member, name: "b", scope: !10, file: !1, line: 2, baseType: !13, size: 64)
!13 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !14, size: 64)
!14 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "B", file: !1, line: 3, size: 64, elements: !15, identifier: "_ZTS1B")
!15 = !{!16}
!16 = !DIDerivedType(tag: DW_TAG_member, name: "a", scope: !14, file: !1, line: 4, baseType: !17, size: 64)
!17 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !10, size: 64)
!18 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !10, size: 64)

!30 = !DIGlobalVariableExpression(var: !31, expr: !DIExpression())
!31 = distinct !DIGlobalVariable(name: "ga", scope: !0, file: !1, line: 5, type: !18, isLocal: false, isDefinition: true)

!40 = !DIGlobalVariableExpression(var: !41, expr: !DIExpression())
!41 = distinct !DIGlobalVariable(name: "gd1", scope: !0, file: !1, line: 22, type: !44, isLocal: false, isDefinition: true)
!42 = !DIGlobalVariableExpression(var: !43, expr: !DIExpression())
!43 = distinct !DIGlobalVariable(name: "gd2", scope: !0, file: !1, line: 23, type: !45, isLocal: false, isDefinition: true)
!44 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "D", file: !1, line: 20, size: 32, identifier: "_ZTS1D")
!45 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "D", file: !1, line: 21, size: 32, identifier: "_ZTS1D")

!50 = distinct !DISubprogram(name: "h", linkageName: "h", file: !1, line: 30, type: !51, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !53)
!51 = !DISubroutineType(types: !52)
!52 = !{null}
!53 = !{!54}
!54 = !DILocalVariable(name: "l", scope: !50, file: !1, line: 31, type: !56)
!55 = !DILocation(line: 30, column: 1, scope: !50)
!56 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "L", scope: !50, file: !1, line: 31, size: 32)
