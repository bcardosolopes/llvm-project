; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s | mlir-translate -mlir-to-llvmir | FileCheck %s

; The two-bit MS inheritance field (bits 16 and 17) round-trips as one value.

; CHECK: !DICompositeType(tag: DW_TAG_class_type, name: "M"{{.*}}flags: DIFlagMultipleInheritance | DIFlagTypePassByValue,
; CHECK: !DISubprogram(name: "single"{{.*}}flags: DIFlagSingleInheritance | DIFlagPrototyped,
; CHECK: !DISubprogram(name: "multiple"{{.*}}flags: DIFlagMultipleInheritance | DIFlagPrototyped,
; CHECK: !DISubprogram(name: "virtual"{{.*}}flags: DIFlagVirtualInheritance | DIFlagPrototyped,

%M = type { i8 }
@m = global %M zeroinitializer, !dbg !20

define void @single() !dbg !3 {
  ret void
}
define void @multiple() !dbg !4 {
  ret void
}
define void @virtual() !dbg !5 {
  ret void
}

!llvm.module.flags = !{!0}
!llvm.dbg.cu = !{!1}

!0 = !{i32 2, !"Debug Info Version", i32 3}
!1 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !2, globals: !23)
!2 = !DIFile(filename: "inherit.cpp", directory: "")
!3 = distinct !DISubprogram(name: "single", scope: !2, file: !2, flags: DIFlagPrototyped | DIFlagSingleInheritance, spFlags: DISPFlagDefinition, unit: !1)
!4 = distinct !DISubprogram(name: "multiple", scope: !2, file: !2, flags: DIFlagPrototyped | DIFlagMultipleInheritance, spFlags: DISPFlagDefinition, unit: !1)
!5 = distinct !DISubprogram(name: "virtual", scope: !2, file: !2, flags: DIFlagPrototyped | DIFlagVirtualInheritance, spFlags: DISPFlagDefinition, unit: !1)
!20 = !DIGlobalVariableExpression(var: !21, expr: !DIExpression())
!21 = distinct !DIGlobalVariable(name: "m", scope: !1, file: !2, line: 1, type: !22, isLocal: false, isDefinition: true)
!22 = distinct !DICompositeType(tag: DW_TAG_class_type, name: "M", file: !2, line: 1, size: 8, flags: DIFlagTypePassByValue | DIFlagMultipleInheritance, elements: !24, identifier: "M")
!23 = !{!20}
!24 = !{}
