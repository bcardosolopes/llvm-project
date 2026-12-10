; RUN: mlir-translate -import-llvm %s | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck --check-prefix=EXPORT %s

; Swift writes the module that a compile unit imports implicitly as an
; imported entity without a scope. The import gives it the compile unit's
; file as its scope, and keeps the one with a scope as it is.

; CHECK-DAG: #llvm.di_imported_entity<tag = DW_TAG_imported_module, scope = #di_file, entity = #di_module>
; CHECK-DAG: #llvm.di_imported_entity<tag = DW_TAG_imported_module, scope = #di_file, entity = #di_module, file = #di_file>

; EXPORT: !DIImportedEntity(tag: DW_TAG_imported_module, scope: ![[FILE:[0-9]+]], entity: ![[MOD:[0-9]+]])
; EXPORT: !DIImportedEntity(tag: DW_TAG_imported_module, scope: ![[FILE]], entity: ![[MOD]], file: ![[FILE]])
; EXPORT-NOT: !DIImportedEntity(

define void @f() !dbg !5 {
  ret void
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!10}

!0 = distinct !DICompileUnit(language: DW_LANG_Swift, file: !1, isOptimized: true, emissionKind: FullDebug, imports: !2)
!1 = !DIFile(filename: "a.swift", directory: "/")
!2 = !{!3, !4}
!3 = !DIImportedEntity(tag: DW_TAG_imported_module, scope: null, entity: !6)
!4 = !DIImportedEntity(tag: DW_TAG_imported_module, scope: !1, entity: !6, file: !1)
!5 = distinct !DISubprogram(name: "f", scope: !1, file: !1, line: 1, unit: !0, spFlags: DISPFlagDefinition)
!6 = !DIModule(scope: null, name: "Swift")
!10 = !{i32 2, !"Debug Info Version", i32 3}
