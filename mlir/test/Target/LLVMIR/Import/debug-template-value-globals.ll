; RUN: mlir-translate -import-llvm -pass-import -mlir-print-debuginfo %s \
; RUN:   | FileCheck %s
; RUN: mlir-translate -import-llvm -pass-import -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck --check-prefix=EXPORT %s
; Without -pass-import, as upstream's import.
; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | FileCheck --check-prefix=DEFAULT %s
; DEFAULT-NOT: llvm.dbg.template_value_globals

; The import lists the globals that template value parameters name, so that
; a pass renaming or deleting other globals can skip the debug info.

; CHECK: module attributes {{{.*}}llvm.dbg.template_value_globals = [@g, @h]

; EXPORT-NOT: template_value_globals
; EXPORT: !DITemplateValueParameter(name: "P", type: !{{[0-9]+}}, value: ptr @g)

@g = global i32 1
@h = global i32 2

define void @f() !dbg !3 {
  ret void
}

!llvm.dbg.cu = !{!1}
!llvm.module.flags = !{!0}

!0 = !{i32 2, !"Debug Info Version", i32 3}
!1 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !2, isOptimized: true, emissionKind: FullDebug)
!2 = !DIFile(filename: "t.cpp", directory: "/src")
!3 = distinct !DISubprogram(name: "f", linkageName: "f", scope: !2, file: !2, line: 1, type: !4, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !1, templateParams: !6)
!4 = !DISubroutineType(types: !5)
!5 = !{null}
!6 = !{!7, !10}
!7 = !DITemplateValueParameter(name: "P", type: !8, value: ptr @g)
!8 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !9, size: 64)
!9 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!10 = !DITemplateValueParameter(name: "Q", type: !8, value: ptr @h)
