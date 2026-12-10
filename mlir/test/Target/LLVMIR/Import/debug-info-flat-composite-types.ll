; RUN: mlir-translate -import-llvm -flat-composite-types %s \
; RUN:   | FileCheck --check-prefix=MLIR %s
; RUN: mlir-translate -import-llvm -flat-composite-types -mlir-print-debuginfo %s \
; RUN:   | mlir-opt -emit-bytecode | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s
; RUN: mlir-translate -import-llvm -compact-locations -mlir-print-debuginfo %s \
; RUN:   | FileCheck --check-prefix=LOC %s
; RUN: mlir-translate -import-llvm -compact-locations -mlir-print-debuginfo %s \
; RUN:   | FileCheck --check-prefix=NOFILE %s
; RUN: mlir-translate -import-llvm -flat-composite-types -compact-locations \
; RUN:   -mlir-print-debuginfo %s | mlir-opt -emit-bytecode \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s

; With flat composite types each composite type is imported in full once, in
; the module's llvm.di_composite_types, and everything else names it by its
; recursive id: its ODR identifier if it has one (a declaration's apart from
; the definition's), an id of this import if not. The export resolves each
; name to its entry.

; MLIR-DAG: #[[S:.*]] = #llvm.di_composite_type<recId = "_ZTS1S", isRecSelf = true>
; MLIR-DAG: #[[F:.*]] = #llvm.di_composite_type<recId = "_ZTS1F (declaration)", isRecSelf = true>
; MLIR-DAG: #[[T:.*]] = #llvm.di_composite_type<recId = distinct[{{[0-9]+}}]<>, isRecSelf = true>
; MLIR-DAG: #llvm.di_derived_type<tag = DW_TAG_pointer_type, baseType = #[[S]]
; MLIR-DAG: #llvm.di_derived_type<tag = DW_TAG_pointer_type, baseType = #[[F]]
; MLIR-DAG: #[[SDEF:.*]] = #llvm.di_composite_type<recId = "_ZTS1S", tag = DW_TAG_structure_type, name = "S", {{.*}}identifier = "_ZTS1S">
; MLIR-DAG: #[[FDECL:.*]] = #llvm.di_composite_type<recId = "_ZTS1F (declaration)", tag = DW_TAG_structure_type, name = "F", {{.*}}flags = "FwdDecl|TypePassByValue", identifier = "_ZTS1F", uniqued = true>
; MLIR-DAG: #[[TDEF:.*]] = #llvm.di_composite_type<recId = distinct[{{[0-9]+}}]<>, tag = DW_TAG_structure_type, name = "T", {{.*}}id = distinct
; MLIR: llvm.di_composite_types = [

; With compact locations an instruction's location is its line and column fused
; with its scope, and a function's is its subprogram alone. No location names
; the file.
; LOC-DAG: #[[UNKNOWN:.*]] = loc(unknown)
; LOC-DAG: loc(fused<#{{.*}}>[#[[UNKNOWN]]])
; LOC-DAG: #[[INSTLINE:.*]] = loc("{{-?}}":4:1)
; LOC-DAG: loc(fused<#{{.*}}>[#[[INSTLINE]]])
; NOFILE-NOT: "s.cpp":

; Both round trips export the function's subprogram and each instruction's
; line, column and scope, which is all the compact locations keep.
; CHECK: define i32 @_ZN1S3getEv(ptr %0, ptr %1) !dbg ![[SP:[0-9]+]]
; CHECK: #dbg_value(ptr %0, ![[THIS:[0-9]+]], !DIExpression(), ![[L:[0-9]+]])
; CHECK: ret i32 0, !dbg ![[L]]
; CHECK-DAG: ![[SP]] = distinct !DISubprogram(name: "get", linkageName: "_ZN1S3getEv", {{.*}}line: 4,
; CHECK-DAG: ![[L]] = !DILocation(line: 4, column: 1, scope: ![[SP]])
; CHECK-DAG: ![[THIS]] = !DILocalVariable(name: "this", arg: 1, scope: ![[SP]]
; CHECK-DAG: ![[SNODE:[0-9]+]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "S", {{.*}}elements: ![[ELTS:[0-9]+]], identifier: "_ZTS1S")
; CHECK-DAG: ![[ELTS]] = !{![[NEXT:[0-9]+]], ![[V:[0-9]+]], ![[GETDECL:[0-9]+]]}
; CHECK-DAG: ![[NEXT]] = !DIDerivedType(tag: DW_TAG_member, name: "next", scope: ![[SNODE]], {{.*}}baseType: ![[SPTR:[0-9]+]]
; CHECK-DAG: ![[SPTR]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[SNODE]], size: 64)
; CHECK-DAG: ![[GETDECL]] = !DISubprogram(name: "get", linkageName: "_ZN1S3getEv", scope: ![[SNODE]]
; CHECK-DAG: !DICompositeType(tag: DW_TAG_structure_type, name: "F", {{.*}}flags: DIFlagFwdDecl | DIFlagTypePassByValue, identifier: "_ZTS1F")
; CHECK-DAG: distinct !DICompositeType(tag: DW_TAG_structure_type, name: "T", {{.*}}elements: ![[TELTS:[0-9]+]])
; CHECK-NOT: name: "S", file

%struct.T = type { i32 }

@g = global %struct.T zeroinitializer, !dbg !20

define i32 @_ZN1S3getEv(ptr %this, ptr %f) !dbg !15 {
  call void @llvm.dbg.value(metadata ptr %this, metadata !17, metadata !DIExpression()), !dbg !18
  call void @llvm.dbg.value(metadata ptr %f, metadata !26, metadata !DIExpression()), !dbg !18
  ret i32 0, !dbg !18
}

declare void @llvm.dbg.value(metadata, metadata, metadata)

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !1, emissionKind: FullDebug, globals: !19)
!1 = !DIFile(filename: "s.cpp", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "S", file: !1, line: 1, size: 128, elements: !4, identifier: "_ZTS1S")
!4 = !{!5, !7, !8}
!5 = !DIDerivedType(tag: DW_TAG_member, name: "next", scope: !3, file: !1, line: 2, baseType: !6, size: 64)
!6 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !3, size: 64)
!7 = !DIDerivedType(tag: DW_TAG_member, name: "v", scope: !3, file: !1, line: 3, baseType: !9, size: 32, offset: 64)
!8 = !DISubprogram(name: "get", linkageName: "_ZN1S3getEv", scope: !3, file: !1, line: 4, type: !10, spFlags: 0)
!9 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!10 = !DISubroutineType(types: !11)
!11 = !{!9, !6, !24}
!15 = distinct !DISubprogram(name: "get", linkageName: "_ZN1S3getEv", scope: !3, file: !1, line: 4, type: !10, spFlags: DISPFlagDefinition, unit: !0, declaration: !8)
!17 = !DILocalVariable(name: "this", arg: 1, scope: !15, type: !6, flags: DIFlagArtificial | DIFlagObjectPointer)
!18 = !DILocation(line: 4, column: 1, scope: !15)
!19 = !{!20}
!20 = !DIGlobalVariableExpression(var: !21, expr: !DIExpression())
!21 = distinct !DIGlobalVariable(name: "g", scope: !0, file: !1, line: 6, type: !22, isLocal: false, isDefinition: true)
!22 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "T", file: !1, line: 7, size: 32, elements: !23)
!23 = !{!25}
!24 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !27, size: 64)
!25 = !DIDerivedType(tag: DW_TAG_member, name: "x", scope: !22, file: !1, line: 7, baseType: !9, size: 32)
!26 = !DILocalVariable(name: "f", arg: 2, scope: !15, type: !24)
!27 = !DICompositeType(tag: DW_TAG_structure_type, name: "F", file: !1, line: 8, flags: DIFlagFwdDecl | DIFlagTypePassByValue, identifier: "_ZTS1F")
