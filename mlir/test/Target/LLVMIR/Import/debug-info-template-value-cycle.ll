; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s

; A uniqued struct in a cycle whose template parameter names a global the
; export creates after the function signature that reaches the struct: the
; cycle is resolved once the parameter has its value.

; CHECK: !DICompositeType(tag: DW_TAG_structure_type, name: "S<&g>",{{.*}}templateParams: ![[PARAMS:[0-9]+]])
; CHECK: ![[PARAMS]] = !{![[P:[0-9]+]]}
; CHECK: ![[P]] = !DITemplateValueParameter(name: "P", type: !{{[0-9]+}}, value: ptr @g)

@g = global i32 0
define void @f(ptr %s) !dbg !10 {
  ret void, !dbg !30
}
!llvm.dbg.cu = !{!1}
!llvm.module.flags = !{!0}
!0 = !{i32 2, !"Debug Info Version", i32 3}
!1 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !2, producer: "x", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "t.cpp", directory: "/tmp")
!3 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!4 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !3, size: 64)
!10 = distinct !DISubprogram(name: "f", scope: !2, file: !2, line: 1, type: !11, spFlags: DISPFlagDefinition, unit: !1)
!11 = !DISubroutineType(types: !12)
!12 = !{null, !13}
!13 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !40, size: 64)
!30 = !DILocation(line: 1, column: 1, scope: !10)
!40 = !DICompositeType(tag: DW_TAG_structure_type, name: "S<&g>", file: !2, line: 5, size: 64, elements: !41, templateParams: !43)
!41 = !{!42}
!42 = !DIDerivedType(tag: DW_TAG_member, name: "next", scope: !40, file: !2, line: 5, baseType: !13, size: 64)
!43 = !{!44}
!44 = !DITemplateValueParameter(name: "P", type: !4, value: ptr @g)
