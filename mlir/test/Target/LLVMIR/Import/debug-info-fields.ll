; RUN: mlir-translate -import-llvm -convert-debug-rec-to-intrinsics -mlir-print-debuginfo %s \
; RUN:   | mlir-opt -emit-bytecode | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s
; RUN: mlir-translate -import-llvm -convert-debug-rec-to-intrinsics -mlir-print-debuginfo %s \
; RUN:   | mlir-opt -emit-bytecode | mlir-translate -mlir-to-llvmir \
; RUN:   | grep -c 'name: "Inner"' | FileCheck --check-prefix=ONCE %s
; RUN: mlir-translate -import-llvm -convert-debug-rec-to-intrinsics -pass-import -mlir-print-debuginfo %s \
; RUN:   | mlir-opt -emit-bytecode | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck --check-prefix=ARGS %s

; Debug info that reaches DWARF survives an import, the bytecode writer and
; reader, and an export.

; A derived type keeps its file, line, scope, flags and the constant in its
; extra data: a member's accessibility, the artificial object pointer that
; marks `this`, a static member's integer or float value, a bit-field's storage
; offset, and the namespace of a typedef. It also keeps a member's annotations.

define void @_ZN1S1fEv(ptr %this, i32 %t) !dbg !10 {
  ret void
}

!llvm.module.flags = !{!0}
!llvm.dbg.cu = !{!1, !77, !60}

!0 = !{i32 2, !"Debug Info Version", i32 3}
!1 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !2, isOptimized: true, emissionKind: FullDebug)
!2 = !DIFile(filename: "roundtrip.cpp", directory: "/src")
!3 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!4 = distinct !DICompositeType(tag: DW_TAG_class_type, name: "S", file: !2, line: 2, size: 96, flags: DIFlagTypePassByValue, elements: !5, identifier: "_ZTS1S")
!5 = !{!6, !7, !8, !15, !16}
!6 = !DIDerivedType(tag: DW_TAG_member, name: "a", scope: !4, file: !2, line: 3, baseType: !3, size: 32, flags: DIFlagPrivate)
!7 = !DIDerivedType(tag: DW_TAG_member, name: "k", scope: !4, file: !2, line: 4, baseType: !3, flags: DIFlagPublic | DIFlagStaticMember, extraData: i32 7)
!8 = !DIDerivedType(tag: DW_TAG_member, name: "b", scope: !4, file: !2, line: 5, baseType: !3, size: 3, offset: 32, flags: DIFlagProtected | DIFlagBitField, extraData: i64 32)
!9 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !4, size: 64, flags: DIFlagArtificial | DIFlagObjectPointer)
!10 = distinct !DISubprogram(name: "f", linkageName: "_ZN1S1fEv", scope: !4, file: !2, line: 8, type: !11, spFlags: DISPFlagDefinition, unit: !1)
!11 = !DISubroutineType(types: !12)
!12 = !{null, !9, !13}
!13 = !DIDerivedType(tag: DW_TAG_typedef, name: "T", scope: !14, file: !2, line: 1, baseType: !3)
!14 = !DINamespace(name: "N", scope: null)
!15 = !DIDerivedType(tag: DW_TAG_member, name: "d", scope: !4, file: !2, line: 6, baseType: !17, flags: DIFlagPublic | DIFlagStaticMember, extraData: double 1.5)
!16 = !DIDerivedType(tag: DW_TAG_member, name: "c", scope: !4, file: !2, line: 7, baseType: !3, size: 32, offset: 64, flags: DIFlagPrivate, annotations: !18)
!17 = !DIBasicType(name: "double", size: 64, encoding: DW_ATE_float)
!18 = !{!19}
!19 = !{!"btf_decl_tag", !"tag"}

; CHECK-DAG: !DIDerivedType(tag: DW_TAG_member, name: "a", scope: ![[S:[0-9]+]], file: ![[FILE:[0-9]+]], line: 3, baseType: ![[INT:[0-9]+]], size: 32, flags: DIFlagPrivate)
; CHECK-DAG: !DIDerivedType(tag: DW_TAG_member, name: "k", scope: ![[S]], file: ![[FILE]], line: 4, baseType: ![[INT]], flags: DIFlagPublic | DIFlagStaticMember, extraData: i32 7)
; CHECK-DAG: !DIDerivedType(tag: DW_TAG_member, name: "b", scope: ![[S]], file: ![[FILE]], line: 5, baseType: ![[INT]], size: 3, offset: 32, flags: DIFlagProtected | DIFlagBitField, extraData: i64 32)
; CHECK-DAG: !DIDerivedType(tag: DW_TAG_member, name: "d", scope: ![[S]], file: ![[FILE]], line: 6, baseType: ![[DOUBLE:[0-9]+]], flags: DIFlagPublic | DIFlagStaticMember, extraData: double 1.500000e+00)
; CHECK-DAG: ![[DOUBLE]] = !DIBasicType(name: "double", size: 64, encoding: DW_ATE_float)
; CHECK-DAG: !DIDerivedType(tag: DW_TAG_member, name: "c", scope: ![[S]], file: ![[FILE]], line: 7, baseType: ![[INT]], size: 32, offset: 64, flags: DIFlagPrivate, annotations: ![[ANNOTATIONS:[0-9]+]])
; CHECK-DAG: ![[ANNOTATIONS]] = !{![[TAG:[0-9]+]]}
; CHECK-DAG: ![[TAG]] = !{!"btf_decl_tag", !"tag"}
; CHECK-DAG: !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[S]], size: 64, flags: DIFlagArtificial | DIFlagObjectPointer)
; CHECK-DAG: !DIDerivedType(tag: DW_TAG_typedef, name: "T", scope: ![[NS:[0-9]+]], file: ![[FILE]], line: 1, baseType: ![[INT]])
; CHECK-DAG: ![[NS]] = !DINamespace(name: "N", scope: null)


; An enumeration type keeps its enumerators, signed and unsigned, of any width.

define void @_Z1gN1N1EE(i32 %e) !dbg !22 {
  ret void
}

!20 = distinct !DICompositeType(tag: DW_TAG_enumeration_type, name: "E", file: !2, line: 11, baseType: !3, size: 32, flags: DIFlagEnumClass, elements: !21, identifier: "_ZTS1E")
!21 = !{!25, !26, !27}
!22 = distinct !DISubprogram(name: "g", linkageName: "_Z1gN1N1EE", file: !2, line: 13, type: !23, spFlags: DISPFlagDefinition, unit: !1)
!23 = !DISubroutineType(types: !24)
!24 = !{null, !20}
!25 = !DIEnumerator(name: "Neg", value: -2)
!26 = !DIEnumerator(name: "Big", value: 18446744073709551615, isUnsigned: true)
!27 = !DIEnumerator(name: "Zero", value: 0)

; CHECK-DAG: !DICompositeType(tag: DW_TAG_enumeration_type, name: "E", {{.*}}elements: ![[ELEMENTS:[0-9]+]]
; CHECK-DAG: ![[ELEMENTS]] = !{![[NEG:[0-9]+]], ![[BIG:[0-9]+]], ![[ZERO:[0-9]+]]}
; CHECK-DAG: ![[NEG]] = !DIEnumerator(name: "Neg", value: -2)
; CHECK-DAG: ![[BIG]] = !DIEnumerator(name: "Big", value: 18446744073709551615, isUnsigned: true)
; CHECK-DAG: ![[ZERO]] = !DIEnumerator(name: "Zero", value: 0)

; Template parameters of every kind: a type, an integer, the address of a
; function, a template template, a pack, the address of a global, which the
; export creates after the function whose debug info names it, a defaulted
; value and a float. A function keeps the types it can throw, a class its
; vtable holder, a virtual member function its class, vtable slot and this
; adjustment, a static data member's definition its declaration, and a
; ref-qualified member function's type its flag.

@_ZN1V1kE = global i32 1, !dbg !50

define void @_Z1hv() !dbg !30 {
  ret void
}

define void @_ZN1V4callEv() !dbg !43 {
  ret void
}

!30 = distinct !DISubprogram(name: "h", linkageName: "_Z1hv", file: !2, line: 20, type: !31, spFlags: DISPFlagDefinition, unit: !1, templateParams: !33, thrownTypes: !55)
!31 = !DISubroutineType(types: !32)
!32 = !{null, !40}
!33 = !{!34, !35, !36, !37, !38, !52, !53, !54}
!34 = !DITemplateTypeParameter(name: "T", type: !3)
!35 = !DITemplateValueParameter(name: "N", type: !3, value: i32 4)
!36 = !DITemplateValueParameter(name: "F", type: !39, value: ptr @_Z1hv)
!37 = !DITemplateValueParameter(tag: DW_TAG_GNU_template_template_param, name: "C", value: !"Box")
!38 = !DITemplateValueParameter(tag: DW_TAG_GNU_template_parameter_pack, name: "Rest", value: !{!34, !44})
!39 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !31, size: 64)
!40 = distinct !DICompositeType(tag: DW_TAG_class_type, name: "V", file: !2, line: 21, size: 64, flags: DIFlagTypePassByReference | DIFlagNonTrivial, elements: !41, vtableHolder: !40, templateParams: !45, identifier: "_ZTS1V")
!41 = !{!42, !46, !49}
!42 = !DISubprogram(name: "call", linkageName: "_ZN1V4callEv", scope: !40, file: !2, line: 22, type: !47, containingType: !40, virtualIndex: 2, thisAdjustment: 8, flags: DIFlagPrototyped, spFlags: DISPFlagVirtual)
!43 = distinct !DISubprogram(name: "call", linkageName: "_ZN1V4callEv", scope: !40, file: !2, line: 24, type: !47, spFlags: DISPFlagDefinition, unit: !1, declaration: !42)
!44 = !DITemplateTypeParameter(type: !3, defaulted: true)
!45 = !{!34}
!46 = !DIDerivedType(tag: DW_TAG_member, name: "k", scope: !40, file: !2, line: 23, baseType: !3, flags: DIFlagStaticMember)
!47 = !DISubroutineType(flags: DIFlagLValueReference, types: !48)
!48 = !{null}
!49 = !DIDerivedType(tag: DW_TAG_member, name: "_vptr$V", scope: !2, file: !2, baseType: !39, size: 64, flags: DIFlagArtificial)
!50 = !DIGlobalVariableExpression(var: !51, expr: !DIExpression())
!51 = distinct !DIGlobalVariable(name: "k", linkageName: "_ZN1V1kE", scope: !1, file: !2, line: 26, type: !3, isLocal: false, isDefinition: true, declaration: !46, templateParams: !45)
!52 = !DITemplateValueParameter(name: "P", type: !39, value: ptr @_ZN1V1kE)
!53 = !DITemplateValueParameter(name: "D", type: !3, defaulted: true, value: i32 0)
!54 = !DITemplateValueParameter(name: "X", type: !56, value: float 1.5)
!55 = !{!3}
!56 = !DIBasicType(name: "float", size: 32, encoding: DW_ATE_float)

; CHECK-DAG: distinct !DISubprogram(name: "h", {{.*}}templateParams: ![[PARAMS:[0-9]+]]{{.*}}thrownTypes: ![[THROWN:[0-9]+]]
; CHECK-DAG: ![[PARAMS]] = !{![[T:[0-9]+]], ![[N:[0-9]+]], ![[F:[0-9]+]], ![[C:[0-9]+]], ![[REST:[0-9]+]], ![[P:[0-9]+]], ![[VDEF:[0-9]+]], ![[FLT:[0-9]+]]}
; CHECK-DAG: ![[THROWN]] = !{![[INT]]}
; CHECK-DAG: ![[T]] = !DITemplateTypeParameter(name: "T", type: ![[INT]])
; CHECK-DAG: ![[N]] = !DITemplateValueParameter(name: "N", type: ![[INT]], value: i32 4)
; CHECK-DAG: ![[F]] = !DITemplateValueParameter(name: "F", type: !{{[0-9]+}}, value: ptr @_Z1hv)
; CHECK-DAG: ![[C]] = !DITemplateValueParameter(tag: DW_TAG_GNU_template_template_param, name: "C", value: !"Box")
; CHECK-DAG: ![[REST]] = !DITemplateValueParameter(tag: DW_TAG_GNU_template_parameter_pack, name: "Rest", value: ![[PACK:[0-9]+]])
; CHECK-DAG: ![[PACK]] = !{![[T]], ![[DEFAULTED:[0-9]+]]}
; CHECK-DAG: ![[DEFAULTED]] = !DITemplateTypeParameter(type: ![[INT]], defaulted: true)
; CHECK-DAG: ![[P]] = !DITemplateValueParameter(name: "P", type: !{{[0-9]+}}, value: ptr @_ZN1V1kE)
; CHECK-DAG: ![[VDEF]] = !DITemplateValueParameter(name: "D", type: ![[INT]], defaulted: true, value: i32 0)
; CHECK-DAG: ![[FLT]] = !DITemplateValueParameter(name: "X", type: !{{[0-9]+}}, value: float 1.500000e+00)
; CHECK-DAG: ![[V:[0-9]+]] = distinct !DICompositeType(tag: DW_TAG_class_type, name: "V", {{.*}}vtableHolder: ![[V]], templateParams: ![[VPARAMS:[0-9]+]], identifier: "_ZTS1V")
; CHECK-DAG: ![[VPARAMS]] = !{![[T]]}
; CHECK-DAG: !DISubprogram(name: "call", linkageName: "_ZN1V4callEv", scope: ![[V]], file: ![[FILE]], line: 22, type: ![[CALLTYPE:[0-9]+]], containingType: ![[V]], virtualIndex: 2, thisAdjustment: 8, flags: DIFlagPrototyped, spFlags: DISPFlagVirtual)
; CHECK-DAG: ![[CALLTYPE]] = !DISubroutineType(flags: DIFlagLValueReference, types: !{{[0-9]+}})
; CHECK-DAG: distinct !DIGlobalVariable(name: "k", linkageName: "_ZN1V1kE", {{.*}}declaration: ![[KDECL:[0-9]+]], templateParams: ![[VPARAMS]])
; CHECK-DAG: ![[KDECL]] = !DIDerivedType(tag: DW_TAG_member, name: "k", scope: ![[V]]

; A compile unit keeps its fields, and its lists of imported entities,
; enumeration types, retained types and global variables, including a constant
; whose variable is gone and a namespace's variable, which no list but the
; unit's points at. Nothing else in the module refers to this unit. A unit
; with no lists that nothing refers to either, listed before it, stays before
; it in `!llvm.dbg.cu`.

@_ZN2NS1gE = global i32 2, !dbg !67

!60 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !61, producer: "clang", isOptimized: true, flags: "-O2 -g", runtimeVersion: 2, splitDebugFilename: "unit.dwo", emissionKind: FullDebug, enums: !62, retainedTypes: !65, globals: !66, imports: !72, dwoId: 7, splitDebugInlining: false, debugInfoForProfiling: true, rangesBaseAddress: true, sysroot: "/sysroot", sdk: "android")
!61 = !DIFile(filename: "unit.cpp", directory: "/src")
!62 = !{!63}
!63 = !DICompositeType(tag: DW_TAG_enumeration_type, name: "Unused", file: !61, line: 1, baseType: !3, size: 32, elements: !64)
!64 = !{!DIEnumerator(name: "A", value: 0)}
!65 = !{!76}
!66 = !{!67, !69}
!67 = !DIGlobalVariableExpression(var: !68, expr: !DIExpression())
!68 = distinct !DIGlobalVariable(name: "g", linkageName: "_ZN2NS1gE", scope: !70, file: !61, line: 3, type: !3, isLocal: false, isDefinition: true)
!69 = !DIGlobalVariableExpression(var: !71, expr: !DIExpression(DW_OP_constu, 42, DW_OP_stack_value))
!70 = !DINamespace(name: "NS", scope: null)
!71 = distinct !DIGlobalVariable(name: "folded", scope: !60, file: !61, line: 4, type: !3, isLocal: true, isDefinition: true)
!72 = !{!73, !74}
!73 = !DIImportedEntity(tag: DW_TAG_imported_declaration, scope: !70, entity: !75, file: !61, line: 5)
!74 = !DIImportedEntity(tag: DW_TAG_imported_module, scope: !60, entity: !70, file: !61, line: 6)
!75 = !DISubprogram(name: "decl", linkageName: "_Z4declv", scope: !61, file: !61, line: 7, type: !47, spFlags: 0)
!76 = !DICompositeType(tag: DW_TAG_structure_type, name: "Kept", file: !61, line: 8, size: 8, flags: DIFlagTypePassByValue, elements: !{}, identifier: "_ZTS4Kept")
!77 = distinct !DICompileUnit(language: DW_LANG_C99, file: !78, producer: "plain", emissionKind: FullDebug)
!78 = !DIFile(filename: "plain.c", directory: "/src")

; CHECK-DAG: !llvm.dbg.cu = !{![[CU1:[0-9]+]], ![[PLAIN:[0-9]+]], ![[CU2:[0-9]+]]}
; CHECK-DAG: ![[PLAIN]] = distinct !DICompileUnit(language: DW_LANG_C99, file: !{{[0-9]+}}, producer: "plain"
; CHECK-DAG: ![[CU2]] = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: ![[UNITFILE:[0-9]+]], producer: "clang", isOptimized: true, flags: "-O2 -g", runtimeVersion: 2, splitDebugFilename: "unit.dwo", emissionKind: FullDebug, enums: ![[ENUMS:[0-9]+]], retainedTypes: ![[RETAINED:[0-9]+]], globals: ![[GLOBALS:[0-9]+]], imports: ![[IMPORTS:[0-9]+]], dwoId: 7, splitDebugInlining: false, debugInfoForProfiling: true, rangesBaseAddress: true, sysroot: "/sysroot", sdk: "android")
; CHECK-DAG: ![[ENUMS]] = !{![[UNUSED:[0-9]+]]}
; CHECK-DAG: ![[UNUSED]] = {{(distinct )?}}!DICompositeType(tag: DW_TAG_enumeration_type, name: "Unused"
; CHECK-DAG: ![[RETAINED]] = !{![[KEPT:[0-9]+]]}
; CHECK-DAG: ![[KEPT]] = {{(distinct )?}}!DICompositeType(tag: DW_TAG_structure_type, name: "Kept"
; CHECK-DAG: ![[GLOBALS]] = !{![[G:[0-9]+]], ![[FOLDED:[0-9]+]]}
; CHECK-DAG: ![[G]] = !DIGlobalVariableExpression(var: ![[GVAR:[0-9]+]], expr: !DIExpression())
; CHECK-DAG: ![[GVAR]] = distinct !DIGlobalVariable(name: "g", linkageName: "_ZN2NS1gE"
; CHECK-DAG: ![[FOLDED]] = !DIGlobalVariableExpression(var: ![[FOLDEDVAR:[0-9]+]], expr: !DIExpression(DW_OP_constu, 42, DW_OP_stack_value))
; CHECK-DAG: ![[FOLDEDVAR]] = distinct !DIGlobalVariable(name: "folded", scope: ![[CU2]]
; CHECK-DAG: ![[IMPORTS]] = !{![[USEDECL:[0-9]+]], ![[USENS:[0-9]+]]}
; CHECK-DAG: ![[USEDECL]] = !DIImportedEntity(tag: DW_TAG_imported_declaration, scope: ![[NS2:[0-9]+]], entity: ![[DECL:[0-9]+]], file: ![[UNITFILE]], line: 5)
; CHECK-DAG: ![[USENS]] = !DIImportedEntity(tag: DW_TAG_imported_module, scope: ![[CU2]], entity: ![[NS2]], file: ![[UNITFILE]], line: 6)
; CHECK-DAG: ![[DECL]] = !DISubprogram(name: "decl", linkageName: "_Z4declv"

; Two copies of one callee inlined at the same position keep distinct call
; sites, so DWARF still describes two inlined instances. Instructions of one
; copy keep sharing its call site, and a call site inlined into an inlined
; callee keeps both levels distinct.

define void @_Z6callerv() !dbg !80 {
  call void @llvm.donothing(), !dbg !83
  call void @llvm.donothing(), !dbg !84
  call void @llvm.donothing(), !dbg !87
  call void @llvm.donothing(), !dbg !88
  ret void
}

declare void @llvm.donothing()

!80 = distinct !DISubprogram(name: "caller", linkageName: "_Z6callerv", file: !2, line: 30, type: !47, spFlags: DISPFlagDefinition, unit: !1)
!81 = distinct !DISubprogram(name: "callee", linkageName: "_Z6calleev", file: !2, line: 28, type: !47, spFlags: DISPFlagDefinition, unit: !1)
!83 = !DILocation(line: 28, column: 20, scope: !81, inlinedAt: !85)
!84 = !DILocation(line: 28, column: 20, scope: !81, inlinedAt: !86)
!85 = distinct !DILocation(line: 31, column: 3, scope: !80)
!86 = distinct !DILocation(line: 31, column: 3, scope: !80)
!87 = !DILocation(line: 29, column: 5, scope: !81, inlinedAt: !85)
!88 = !DILocation(line: 40, column: 9, scope: !89, inlinedAt: !90)
!89 = distinct !DISubprogram(name: "inner", linkageName: "_Z5innerv", file: !2, line: 40, type: !47, spFlags: DISPFlagDefinition, unit: !1)
!90 = distinct !DILocation(line: 29, column: 7, scope: !81, inlinedAt: !85)

; CHECK-DAG: call void @llvm.donothing(), !dbg ![[FIRST:[0-9]+]]
; CHECK-DAG: call void @llvm.donothing(), !dbg ![[SECOND:[0-9]+]]
; CHECK-DAG: ![[FIRST]] = !DILocation(line: 28, column: 20, scope: ![[CALLEE:[0-9]+]], inlinedAt: ![[SITE1:[0-9]+]])
; CHECK-DAG: ![[SECOND]] = !DILocation(line: 28, column: 20, scope: ![[CALLEE]], inlinedAt: ![[SITE2:[0-9]+]])
; CHECK-DAG: ![[SITE1]] = distinct !DILocation(line: 31, column: 3, scope: ![[CALLER:[0-9]+]])
; CHECK-DAG: ![[SITE2]] = distinct !DILocation(line: 31, column: 3, scope: ![[CALLER]])
; CHECK-DAG: call void @llvm.donothing(), !dbg ![[SAMECOPY:[0-9]+]]
; CHECK-DAG: ![[SAMECOPY]] = !DILocation(line: 29, column: 5, scope: ![[CALLEE]], inlinedAt: ![[SITE1]])
; CHECK-DAG: call void @llvm.donothing(), !dbg ![[NESTED:[0-9]+]]
; CHECK-DAG: ![[NESTED]] = !DILocation(line: 40, column: 9, scope: ![[INNER:[0-9]+]], inlinedAt: ![[SITE3:[0-9]+]])
; CHECK-DAG: ![[SITE3]] = distinct !DILocation(line: 29, column: 7, scope: ![[CALLEE]], inlinedAt: ![[SITE1]])

; A type in a cycle is imported in two forms: the enumeration in class C is
; reached inside C's cycle, where its scope is C's recursive self-reference,
; and from the function's type, where it is C in full. Both forms carry the
; enumeration's id, so it comes back as one type.

define void @_ZN1C1fENS_5InnerE(ptr %this, i32 %e) !dbg !100 {
  ret void
}

!100 = distinct !DISubprogram(name: "f", scope: !101, file: !2, line: 40, type: !104, spFlags: DISPFlagDefinition, unit: !1, declaration: !107)
!101 = distinct !DICompositeType(tag: DW_TAG_class_type, name: "C", file: !2, line: 35, size: 8, elements: !102)
!102 = !{!103, !107}
!103 = !DICompositeType(tag: DW_TAG_enumeration_type, name: "Inner", scope: !101, file: !2, line: 36, baseType: !3, size: 32, elements: !108)
!104 = !DISubroutineType(types: !105)
!105 = !{null, !106, !103}
!106 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !101, size: 64, flags: DIFlagArtificial | DIFlagObjectPointer)
!107 = !DISubprogram(name: "f", scope: !101, file: !2, line: 37, type: !104, spFlags: 0)
!108 = !{!109}
!109 = !DIEnumerator(name: "X", value: 0)

; ONCE: {{^}}1{{$}}

; A record with an argument list of one live value takes the plain form. Any
; other list becomes a poison kill location that keeps only the expression's
; fragment: two values, a list with an undef, an empty list, a list whose one
; value is undef, and one value the expression uses twice, which has no plain
; form. With -pass-import (ARGS), any other nonempty list keeps its
; values and expression; an empty list still becomes a poison kill location.

define void @_Z4argsll(i64 %a, i64 %b) !dbg !110 {
  call void @llvm.dbg.value(metadata !DIArgList(i64 %a), metadata !111, metadata !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_plus_uconst, 4, DW_OP_stack_value)), !dbg !112
  call void @llvm.dbg.value(metadata !DIArgList(i64 %a, i64 %b), metadata !111, metadata !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_LLVM_arg, 1, DW_OP_plus, DW_OP_stack_value, DW_OP_LLVM_fragment, 0, 32)), !dbg !112
  call void @llvm.dbg.value(metadata !DIArgList(i64 %a, i64 undef), metadata !111, metadata !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_LLVM_arg, 1, DW_OP_plus, DW_OP_stack_value)), !dbg !112
  call void @llvm.dbg.value(metadata !DIArgList(), metadata !111, metadata !DIExpression(DW_OP_constu, 5, DW_OP_stack_value)), !dbg !112
  call void @llvm.dbg.value(metadata !DIArgList(i64 undef), metadata !111, metadata !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_stack_value)), !dbg !112
  call void @llvm.dbg.value(metadata !DIArgList(i64 %b), metadata !111, metadata !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_LLVM_arg, 0, DW_OP_plus, DW_OP_stack_value)), !dbg !112
  ret void
}

declare void @llvm.dbg.value(metadata, metadata, metadata)

!110 = distinct !DISubprogram(name: "args", linkageName: "_Z4argsll", file: !2, line: 50, type: !47, spFlags: DISPFlagDefinition, unit: !1)
!111 = !DILocalVariable(name: "x", scope: !110, file: !2, line: 51, type: !113)
!112 = !DILocation(line: 51, column: 1, scope: !110)
!113 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)

; CHECK-DAG: #dbg_value(i64 %{{[0-9]+}}, ![[X:[0-9]+]], !DIExpression(DW_OP_plus_uconst, 4, DW_OP_stack_value), !{{[0-9]+}})
; CHECK-DAG: #dbg_value(i64 poison, ![[X]], !DIExpression(DW_OP_LLVM_fragment, 0, 32), !{{[0-9]+}})
; CHECK-DAG: #dbg_value(i64 poison, ![[X]], !DIExpression(), !{{[0-9]+}})
; CHECK-DAG: #dbg_value(i64 poison, ![[X]], !DIExpression(), !{{[0-9]+}})
; CHECK-DAG: #dbg_value(i64 poison, ![[X]], !DIExpression(), !{{[0-9]+}})
; CHECK-DAG: #dbg_value(i64 poison, ![[X]], !DIExpression(), !{{[0-9]+}})
; CHECK-DAG: ![[X]] = !DILocalVariable(name: "x"

; ARGS-DAG: #dbg_value(i64 %{{[0-9]+}}, ![[X:[0-9]+]], !DIExpression(DW_OP_plus_uconst, 4, DW_OP_stack_value), !{{[0-9]+}})
; ARGS-DAG: #dbg_value(!DIArgList(i64 %{{[0-9]+}}, i64 %{{[0-9]+}}), ![[X]], !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_LLVM_arg, 1, DW_OP_plus, DW_OP_stack_value, DW_OP_LLVM_fragment, 0, 32), !{{[0-9]+}})
; ARGS-DAG: #dbg_value(!DIArgList(i64 %{{[0-9]+}}, i64 undef), ![[X]], !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_LLVM_arg, 1, DW_OP_plus, DW_OP_stack_value), !{{[0-9]+}})
; ARGS-DAG: #dbg_value(i64 poison, ![[X]], !DIExpression(), !{{[0-9]+}})
; ARGS-DAG: #dbg_value(!DIArgList(i64 undef), ![[X]], !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_stack_value), !{{[0-9]+}})
; ARGS-DAG: #dbg_value(!DIArgList(i64 %{{[0-9]+}}), ![[X]], !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_LLVM_arg, 0, DW_OP_plus, DW_OP_stack_value), !{{[0-9]+}})
; ARGS-DAG: ![[X]] = !DILocalVariable(name: "x"

; A uniqued type in a cycle, as a member's scope is its class, comes back
; uniqued and resolved.

define void @_Z6cyclicv() !dbg !120 {
  ret void
}

!120 = distinct !DISubprogram(name: "cyclic", linkageName: "_Z6cyclicv", file: !2, line: 60, type: !121, spFlags: DISPFlagDefinition, unit: !1)
!121 = !DISubroutineType(types: !122)
!122 = !{null, !123}
!123 = !DICompositeType(tag: DW_TAG_structure_type, name: "Frame", file: !2, line: 61, size: 64, flags: DIFlagArtificial, elements: !124)
!124 = !{!125}
!125 = !DIDerivedType(tag: DW_TAG_member, name: "self", scope: !123, file: !2, line: 61, baseType: !126, size: 64, flags: DIFlagArtificial)
!126 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !123, size: 64)

; CHECK-DAG: ![[FRAME:[0-9]+]] = !DICompositeType(tag: DW_TAG_structure_type, name: "Frame"
; CHECK-DAG: !DIDerivedType(tag: DW_TAG_member, name: "self", scope: ![[FRAME]]
