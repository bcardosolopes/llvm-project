; RUN: mlir-translate -import-llvm -convert-debug-rec-to-intrinsics -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s
; RUN: mlir-translate -import-llvm -convert-debug-rec-to-intrinsics -emit-expensive-warnings %s 2>&1 -o /dev/null \
; RUN:   | FileCheck %s --check-prefix=WARN

; A client that converts debug records to intrinsics before the import
; (`Module::convertFromNewDbgValues`) imports intrinsics, not records, so these
; cases go through `processDebugIntrinsic`.

; A record with an argument list of one live value takes the plain form. Any
; other list becomes a poison kill location that keeps only the expression's
; fragment: two values, a list with an undef, an empty list, a list whose one
; value is undef, and one value the expression uses twice, which has no plain
; form.

; CHECK-LABEL: define void @_Z4argsll(
define void @_Z4argsll(i64 %a, i64 %b) !dbg !3 {
  call void @llvm.dbg.value(metadata !DIArgList(i64 %a), metadata !4, metadata !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_plus_uconst, 4, DW_OP_stack_value)), !dbg !5
  call void @llvm.dbg.value(metadata !DIArgList(i64 %a, i64 %b), metadata !4, metadata !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_LLVM_arg, 1, DW_OP_plus, DW_OP_stack_value, DW_OP_LLVM_fragment, 0, 32)), !dbg !5
  call void @llvm.dbg.value(metadata !DIArgList(i64 %a, i64 undef), metadata !4, metadata !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_LLVM_arg, 1, DW_OP_plus, DW_OP_stack_value)), !dbg !5
  call void @llvm.dbg.value(metadata !DIArgList(), metadata !4, metadata !DIExpression(DW_OP_constu, 5, DW_OP_stack_value)), !dbg !5
  call void @llvm.dbg.value(metadata !DIArgList(i64 undef), metadata !4, metadata !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_stack_value)), !dbg !5
  call void @llvm.dbg.value(metadata !DIArgList(i64 %b), metadata !4, metadata !DIExpression(DW_OP_LLVM_arg, 0, DW_OP_LLVM_arg, 0, DW_OP_plus, DW_OP_stack_value)), !dbg !5
  ret void
}

; CHECK: #dbg_value(i64 %{{[0-9]+}}, ![[$X:[0-9]+]], !DIExpression(DW_OP_plus_uconst, 4, DW_OP_stack_value), !{{[0-9]+}})
; CHECK-NEXT: #dbg_value(i64 poison, ![[$X]], !DIExpression(DW_OP_LLVM_fragment, 0, 32), !{{[0-9]+}})
; CHECK-NEXT: #dbg_value(i64 poison, ![[$X]], !DIExpression(), !{{[0-9]+}})
; CHECK-NEXT: #dbg_value(i64 poison, ![[$X]], !DIExpression(), !{{[0-9]+}})
; CHECK-NEXT: #dbg_value(i64 poison, ![[$X]], !DIExpression(), !{{[0-9]+}})
; CHECK-NEXT: #dbg_value(i64 poison, ![[$X]], !DIExpression(), !{{[0-9]+}})

; WARN: warning: dropped the location of intrinsic: {{.*}}@llvm.dbg.value(metadata !DIArgList(i64 %a, i64 %b)

; A dbg.declare with an argument list is still dropped.

; CHECK-LABEL: define void @declare_list(
; CHECK-NOT: #dbg_declare
; CHECK: ret void
; CHECK: ![[$X]] = !DILocalVariable(name: "x"
; WARN: warning: dropped intrinsic: {{.*}}@llvm.dbg.declare(metadata !DIArgList(ptr %p)
define void @declare_list(ptr %p) !dbg !7 {
  call void @llvm.dbg.declare(metadata !DIArgList(ptr %p), metadata !8, metadata !DIExpression(DW_OP_LLVM_arg, 0)), !dbg !9
  ret void
}

declare void @llvm.dbg.value(metadata, metadata, metadata)
declare void @llvm.dbg.declare(metadata, metadata, metadata)

!llvm.dbg.cu = !{!1}
!llvm.module.flags = !{!0}
!0 = !{i32 2, !"Debug Info Version", i32 3}
!1 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !2, isOptimized: true, emissionKind: FullDebug)
!2 = !DIFile(filename: "debug-intrinsic-arg-list.ll", directory: "/")
!3 = distinct !DISubprogram(name: "args", linkageName: "_Z4argsll", file: !2, line: 50, spFlags: DISPFlagDefinition, unit: !1)
!4 = !DILocalVariable(name: "x", scope: !3, file: !2, line: 51, type: !6)
!5 = !DILocation(line: 51, column: 1, scope: !3)
!6 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!7 = distinct !DISubprogram(name: "declare_list", file: !2, line: 60, spFlags: DISPFlagDefinition, unit: !1)
!8 = !DILocalVariable(name: "y", scope: !7, file: !2, line: 61, type: !6)
!9 = !DILocation(line: 61, column: 1, scope: !7)
