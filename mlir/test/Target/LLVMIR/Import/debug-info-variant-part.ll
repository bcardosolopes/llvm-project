; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-opt -emit-bytecode | mlir-opt | mlir-translate -mlir-to-llvmir | FileCheck %s

; A variant part keeps the member that holds its discriminant, as rustc
; describes enums. The code generator reads it for every member with a
; discriminant value.

; CHECK-DAG: !DICompositeType(tag: DW_TAG_variant_part,{{.*}} discriminator: ![[DISCR:[0-9]+]]
; CHECK-DAG: ![[DISCR]] = !DIDerivedType(tag: DW_TAG_member,{{.*}} baseType: ![[U8:[0-9]+]], size: 8
; CHECK-DAG: ![[U8]] = !DIBasicType(name: "u8"
; CHECK-DAG: !DIDerivedType(tag: DW_TAG_member, name: "A",{{.*}} extraData: i8 0)

@g = global i16 0, !dbg !0

!llvm.dbg.cu = !{!2}
!llvm.module.flags = !{!20}

!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(name: "g", scope: !2, file: !3, line: 1, type: !4, isLocal: false, isDefinition: true)
!2 = distinct !DICompileUnit(language: DW_LANG_Rust, file: !3, producer: "rustc", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !5)
!3 = !DIFile(filename: "lib.rs", directory: "/")
!4 = !DICompositeType(tag: DW_TAG_structure_type, name: "E", scope: !2, file: !3, size: 16, align: 8, elements: !6, identifier: "E")
!5 = !{!0}
!6 = !{!7}
!7 = !DICompositeType(tag: DW_TAG_variant_part, scope: !4, file: !3, size: 16, align: 8, elements: !8, identifier: "E-variant-part", discriminator: !11)
!8 = !{!9}
!9 = !DIDerivedType(tag: DW_TAG_member, name: "A", scope: !7, file: !3, baseType: !10, size: 16, align: 8, extraData: i8 0)
!10 = !DICompositeType(tag: DW_TAG_structure_type, name: "A", scope: !4, file: !3, size: 16, align: 8, elements: !12, identifier: "E::A")
!11 = !DIDerivedType(tag: DW_TAG_member, scope: !4, file: !3, baseType: !13, size: 8, align: 8, flags: DIFlagArtificial)
!12 = !{}
!13 = !DIBasicType(name: "u8", size: 8, encoding: DW_ATE_unsigned)
!20 = !{i32 2, !"Debug Info Version", i32 3}
