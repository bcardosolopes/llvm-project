; RUN: mlir-translate -import-llvm -pass-import -mlir-print-debuginfo -split-input-file %s | FileCheck %s --check-prefix=MLIR
; RUN: mlir-translate -import-llvm -pass-import -split-input-file %s | mlir-translate -mlir-to-llvmir -moved-pass-translation | FileCheck %s --check-prefix=LLVM
; RUN: mlir-translate -import-llvm -split-input-file %s | mlir-translate -mlir-to-llvmir | FileCheck %s --check-prefix=BASE
; Without -moved-pass-translation the export writes template value parameters
; uniqued and global variables distinct, as upstream's does, even from the
; pass import.
; RUN: mlir-translate -import-llvm -pass-import -split-input-file %s | mlir-translate -mlir-to-llvmir | FileCheck %s --check-prefix=BASE

; In the pass import, debug info nodes keep their distinct or uniqued form
; through a round trip (the upstream import, BASE, makes every global variable
; distinct and every template value parameter uniqued):
; a distinct template value parameter and a distinct global variable get an
; id, a uniqued global variable (a declaration) is marked uniqued.

; MLIR-DAG: #llvm.di_template_value_parameter<tag = DW_TAG_template_value_parameter, name = "N"{{.*}}id = distinct[{{[0-9]+}}]<>>
; MLIR-DAG: #llvm.di_global_variable<{{.*}}name = "defined"{{.*}}id = distinct[{{[0-9]+}}]<>>
; MLIR-DAG: #llvm.di_global_variable<{{.*}}name = "declared"{{.*}}uniqued = true>

; LLVM-DAG: = distinct !DITemplateValueParameter(name: "N"
; LLVM-DAG: = distinct !DIGlobalVariable(name: "defined"
; LLVM-DAG: = !DIGlobalVariable(name: "declared"
; BASE-DAG: = !DITemplateValueParameter(name: "N"
; BASE-DAG: = distinct !DIGlobalVariable(name: "defined"
; BASE-DAG: = distinct !DIGlobalVariable(name: "declared"

@defined = global i32 0, !dbg !10

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3}
!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !1, emissionKind: FullDebug, globals: !{!10}, imports: !{!13})
!1 = !DIFile(filename: "a.cpp", directory: ".")
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!5 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "S", file: !1, line: 1, size: 32, templateParams: !{!7})
!7 = distinct !DITemplateValueParameter(name: "N", type: !4, value: i32 3)
!10 = !DIGlobalVariableExpression(var: !11, expr: !DIExpression())
!11 = distinct !DIGlobalVariable(name: "defined", scope: !1, file: !1, line: 3, type: !5, isLocal: false, isDefinition: true)
!12 = !DIGlobalVariable(name: "declared", scope: !1, file: !1, line: 2, type: !4, isLocal: false, isDefinition: false)
!13 = !DIImportedEntity(tag: DW_TAG_imported_declaration, scope: !1, entity: !12, file: !1, line: 4)
