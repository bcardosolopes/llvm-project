; RUN: mlir-translate -import-llvm -flat-composite-types -mlir-print-debuginfo %s \
; RUN:   | FileCheck --check-prefix=MLIR %s
; RUN: mlir-translate -import-llvm -flat-composite-types -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s

; Flat composite types through a pointer to an array whose element type is the
; pointer itself. The array's element type names the array by its `rec_self`
; attribute, and the array has one entry.

; MLIR: #[[SELF:.+]] = #llvm.di_composite_type<recId = [[ID:.+]], isRecSelf = true>
; MLIR: #[[PTR:.+]] = #llvm.di_derived_type<tag = DW_TAG_pointer_type, baseType = #[[SELF]], sizeInBits = 64>
; MLIR: #llvm.di_composite_type<recId = [[ID]], tag = DW_TAG_array_type, baseType = #[[PTR]], sizeInBits = 192,

; CHECK-DAG: !DIGlobalVariable(name: "g", {{.*}}type: ![[PTR:[0-9]+]]
; CHECK-DAG: ![[PTR]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[ARR:[0-9]+]], size: 64)
; CHECK-DAG: ![[ARR]] = !DICompositeType(tag: DW_TAG_array_type, baseType: ![[PTR]], size: 192,

@g = global ptr null, !dbg !30

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !1, emissionKind: FullDebug, globals: !3)
!1 = !DIFile(filename: "c.cpp", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !{!30}
!10 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !11, size: 64)
!11 = !DICompositeType(tag: DW_TAG_array_type, baseType: !10, size: 192, elements: !12)
!12 = !{!13}
!13 = !DISubrange(count: 3)
!30 = !DIGlobalVariableExpression(var: !31, expr: !DIExpression())
!31 = distinct !DIGlobalVariable(name: "g", scope: !0, file: !1, line: 5, type: !10, isLocal: false, isDefinition: true)
