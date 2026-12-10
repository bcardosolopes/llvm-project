; RUN: mlir-translate -import-llvm -compact-locations -mlir-print-debuginfo %s \
; RUN:   | mlir-opt -inline -mlir-print-debuginfo \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s

; Inlining @callee copies its byval argument with operations at the argument's
; location, which is the function's location. The compact location exports as
; no location, so the copy has no line.

; CHECK-LABEL: define void @caller(
; CHECK-NEXT: alloca %struct.S, i64 1, align 8{{$}}
; CHECK-NEXT: call void @llvm.memcpy.p0.p0.i64({{.*}}){{$}}
; CHECK-NEXT: store i64 1, ptr %{{[0-9]+}}, align 8, !dbg ![[L:[0-9]+]]
; CHECK-DAG: ![[L]] = !DILocation(line: 3, column: 3, scope: ![[CALLEE:[0-9]+]], inlinedAt:
; CHECK-DAG: ![[CALLEE]] = distinct !DISubprogram(name: "callee",

%struct.S = type { i64, i64, i64, i64 }

define internal void @callee(ptr byval(%struct.S) align 8 %p) !dbg !3 {
  store i64 1, ptr %p, align 8, !dbg !5
  ret void, !dbg !5
}

define void @caller(ptr %q) !dbg !6 {
  call void @callee(ptr byval(%struct.S) align 8 %q), !dbg !7
  ret void, !dbg !7
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2}
!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus, file: !1, emissionKind: FullDebug)
!1 = !DIFile(filename: "a.cpp", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = distinct !DISubprogram(name: "callee", file: !1, line: 2, type: !4, spFlags: DISPFlagDefinition, unit: !0)
!4 = !DISubroutineType(types: !{null})
!5 = !DILocation(line: 3, column: 3, scope: !3)
!6 = distinct !DISubprogram(name: "caller", file: !1, line: 7, type: !4, spFlags: DISPFlagDefinition, unit: !0)
!7 = !DILocation(line: 8, column: 5, scope: !6)
