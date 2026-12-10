; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir -moved-pass-translation | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir | FileCheck %s --check-prefix=BASE

; With -moved-pass-translation, a compile unit keeps its globals in the order
; the front end listed them, not in the module's order of the variables (which
; a pass that deletes or moves a variable changes): here the module lists @b
; before @a. Without it the module's variables come first, as before.

; BASE: !DICompileUnit({{.*}}globals: ![[GLOBALS:[0-9]+]]
; BASE: ![[GLOBALS]] = !{![[B:[0-9]+]], ![[A:[0-9]+]]}
; BASE: ![[A]] = !DIGlobalVariableExpression(var: ![[AVAR:[0-9]+]]
; BASE: ![[AVAR]] = distinct !DIGlobalVariable(name: "a"

; CHECK: !DICompileUnit({{.*}}globals: ![[GLOBALS:[0-9]+]]
; CHECK: ![[GLOBALS]] = !{![[A:[0-9]+]], ![[B:[0-9]+]]}
; CHECK: ![[A]] = !DIGlobalVariableExpression(var: ![[AVAR:[0-9]+]]
; CHECK: ![[AVAR]] = distinct !DIGlobalVariable(name: "a"

@b = global i32 0, !dbg !6
@a = global i32 0, !dbg !4

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!10}
!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "x", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !2)
!1 = !DIFile(filename: "a.c", directory: "/")
!2 = !{!4, !6}
!3 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!4 = !DIGlobalVariableExpression(var: !5, expr: !DIExpression())
!5 = distinct !DIGlobalVariable(name: "a", scope: !0, file: !1, line: 1, type: !3, isLocal: false, isDefinition: true)
!6 = !DIGlobalVariableExpression(var: !7, expr: !DIExpression())
!7 = distinct !DIGlobalVariable(name: "b", scope: !0, file: !1, line: 2, type: !3, isLocal: false, isDefinition: true)
!10 = !{i32 2, !"Debug Info Version", i32 3}
