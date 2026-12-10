; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s

; Each inlined copy of `g` has its own distinct call site, and the inliner
; keeps the call's Key Instructions atom on it (InlineFunction's
; inlineDebugLoc). The import fuses the call site's atom with it inside its
; distinct id; the export must make the distinct call site with that atom,
; as LLVM's own copy has it.

; CHECK: define void @f()
; CHECK: store i32 1, ptr @p, align 4, !dbg ![[A:[0-9]+]]
; CHECK: store i32 2, ptr @p, align 4, !dbg ![[B:[0-9]+]]
; CHECK-DAG: ![[A]] = !DILocation(line: 5, column: 3, scope: ![[G:[0-9]+]], inlinedAt: ![[SA:[0-9]+]], atomGroup: 1, atomRank: 1)
; CHECK-DAG: ![[B]] = !DILocation(line: 5, column: 3, scope: ![[G]], inlinedAt: ![[SB:[0-9]+]], atomGroup: 3, atomRank: 1)
; CHECK-DAG: ![[SA]] = distinct !DILocation(line: 9, column: 7, scope: ![[F:[0-9]+]], atomGroup: 2, atomRank: 2)
; CHECK-DAG: ![[SB]] = distinct !DILocation(line: 9, column: 7, scope: ![[F]], atomGroup: 4, atomRank: 2)

@p = global i32 0

define void @f() !dbg !10 {
  store i32 1, ptr @p, align 4, !dbg !20
  store i32 2, ptr @p, align 4, !dbg !21
  ret void, !dbg !30
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !1, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "t.cpp", directory: "/")
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !{i32 7, !"Dwarf Version", i32 5}
!4 = !DISubroutineType(types: !{})
!10 = distinct !DISubprogram(name: "f", scope: !1, file: !1, line: 8, type: !4, scopeLine: 8, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, keyInstructions: true)
!15 = distinct !DISubprogram(name: "g", scope: !1, file: !1, line: 4, type: !4, scopeLine: 4, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, keyInstructions: true)
!20 = !DILocation(line: 5, column: 3, scope: !15, inlinedAt: !22, atomGroup: 1, atomRank: 1)
!21 = !DILocation(line: 5, column: 3, scope: !15, inlinedAt: !23, atomGroup: 3, atomRank: 1)
!22 = distinct !DILocation(line: 9, column: 7, scope: !10, atomGroup: 2, atomRank: 2)
!23 = distinct !DILocation(line: 9, column: 7, scope: !10, atomGroup: 4, atomRank: 2)
!30 = !DILocation(line: 10, column: 3, scope: !10, atomGroup: 5, atomRank: 1)
