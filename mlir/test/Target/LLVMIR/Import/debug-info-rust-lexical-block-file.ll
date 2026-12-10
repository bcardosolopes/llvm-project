; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s | mlir-translate -mlir-to-llvmir | FileCheck %s

; rustc scopes the arguments of a function in a lexical block file when the
; function's code is in another file than its subprogram. The block file is a
; uniqued node that the subprogram's retained variables reach in a cycle, so
; the import gives it two forms. The translation keeps it one uniqued node,
; and so one variable for the argument: two variables for one argument make
; DWARF emission fail. A C block file stays distinct, as before.

; CHECK: define void @rust_fn(
; CHECK: #dbg_value(i32 %0, ![[RUST_VAR:[0-9]+]],
; CHECK: define void @c_fn(
; CHECK: #dbg_value(i32 %0, ![[C_VAR:[0-9]+]],

; CHECK-DAG: !DISubprogram(name: "rust_fn",{{.*}} retainedNodes: ![[RUST_RETAINED:[0-9]+]])
; CHECK-DAG: ![[RUST_RETAINED]] = !{![[RUST_VAR]]}
; CHECK-DAG: ![[RUST_VAR]] = !DILocalVariable(name: "x", arg: 1, scope: ![[RUST_FILE:[0-9]+]],
; CHECK-DAG: ![[RUST_FILE]] = !DILexicalBlockFile(
; CHECK-DAG: ![[C_VAR]] = !DILocalVariable(name: "y", arg: 1, scope: ![[C_FILE:[0-9]+]],
; CHECK-DAG: ![[C_FILE]] = distinct !DILexicalBlockFile(

define void @rust_fn(i32 %x) !dbg !10 {
    #dbg_value(i32 %x, !14, !DIExpression(), !16)
  ret void, !dbg !16
}

define void @c_fn(i32 %y) !dbg !20 {
    #dbg_value(i32 %y, !24, !DIExpression(), !26)
  ret void, !dbg !26
}

!llvm.dbg.cu = !{!0, !1}
!llvm.module.flags = !{!2}

!0 = distinct !DICompileUnit(language: DW_LANG_Rust, file: !3, producer: "rustc", isOptimized: true, emissionKind: FullDebug)
!1 = distinct !DICompileUnit(language: DW_LANG_C11, file: !4, producer: "clang", isOptimized: true, emissionKind: FullDebug)
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !DIFile(filename: "lib.rs", directory: "/")
!4 = !DIFile(filename: "lib.c", directory: "/")
!5 = !DIFile(filename: "macro.rs", directory: "/")
!6 = !DIFile(filename: "macro.h", directory: "/")
!7 = !DIBasicType(name: "i32", size: 32, encoding: DW_ATE_signed)
!8 = !DISubroutineType(types: !9)
!9 = !{null, !7}
!10 = distinct !DISubprogram(name: "rust_fn", scope: !3, file: !3, line: 1, type: !8, scopeLine: 1, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !11)
!11 = !{!14}
!13 = !DILexicalBlockFile(scope: !10, file: !5, discriminator: 0)
!14 = !DILocalVariable(name: "x", arg: 1, scope: !13, file: !5, line: 2, type: !7)
!16 = !DILocation(line: 2, scope: !13)
!20 = distinct !DISubprogram(name: "c_fn", scope: !4, file: !4, line: 1, type: !8, scopeLine: 1, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !1, retainedNodes: !21)
!21 = !{!24}
!23 = !DILexicalBlockFile(scope: !20, file: !6, discriminator: 0)
!24 = !DILocalVariable(name: "y", arg: 1, scope: !23, file: !6, line: 2, type: !7)
!26 = !DILocation(line: 2, scope: !23)
