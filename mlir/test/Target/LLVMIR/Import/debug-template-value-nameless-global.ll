; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s | FileCheck %s
; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck --check-prefix=EXPORT %s

; A template value parameter whose value is the address of a nameless global
; names the symbol the import gives that global.

; CHECK: llvm.mlir.global external @[[NAME:mlir.llvm.nameless_global_[0-9]+]](1 : i32)
; CHECK: #llvm.di_template_value_parameter<{{.*}}name = "P", {{.*}}global = "[[NAME]]">

; EXPORT: @[[NAME:mlir.llvm.nameless_global_[0-9]+]] = global i32 1
; EXPORT: !DITemplateValueParameter(name: "P", type: !{{[0-9]+}}, value: ptr @[[NAME]])

@0 = global i32 1

define void @_Z1fILPi0EEvv() !dbg !3 {
  ret void
}

!llvm.dbg.cu = !{!1}
!llvm.module.flags = !{!0}

!0 = !{i32 2, !"Debug Info Version", i32 3}
!1 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !2, isOptimized: true, emissionKind: FullDebug)
!2 = !DIFile(filename: "t.cpp", directory: "/src")
!3 = distinct !DISubprogram(name: "f", linkageName: "_Z1fILPi0EEvv", scope: !2, file: !2, line: 1, type: !4, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !1, templateParams: !6)
!4 = !DISubroutineType(types: !5)
!5 = !{null}
!6 = !{!7}
!7 = !DITemplateValueParameter(name: "P", type: !8, value: ptr @0)
!8 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !9, size: 64)
!9 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
