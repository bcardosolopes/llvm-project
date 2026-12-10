; RUN: mlir-translate -import-llvm -pass-import -mlir-print-debuginfo %s | FileCheck %s
; RUN: mlir-translate -import-llvm -mlir-print-debuginfo %s | FileCheck --check-prefix=BASE %s

; In the pass import, two distinct block files with the same fields are two
; scopes (an `id` each); the upstream import gives none an `id`.
; BASE-NOT: di_lexical_block_file<{{.*}}id =

; CHECK-LABEL: @distinct_lexical_block_files
define i32 @distinct_lexical_block_files(i32 %arg1) {
  ; CHECK: llvm.add {{.*}} loc(#[[LOC0:.*]])
  %1 = add i32 %arg1, %arg1, !dbg !6
  ; CHECK: llvm.mul {{.*}} loc(#[[LOC1:.*]])
  %2 = mul i32 %1, %arg1, !dbg !7
  ; CHECK: llvm.sub {{.*}} loc(#[[LOC2:.*]])
  %3 = sub i32 %2, %arg1, !dbg !9
  ret i32 %3
}
; CHECK-DAG: #[[LB0:.+]] = #llvm.di_lexical_block_file<scope = #{{.*}}, file = #{{.*}}, discriminator = 1, id = distinct[[[ID0:[0-9]+]]]<>>
; CHECK-DAG: #[[LB1:.+]] = #llvm.di_lexical_block_file<scope = #{{.*}}, file = #{{.*}}, discriminator = 1, id = distinct[[[ID1:[0-9]+]]]<>>
; CHECK-DAG: #[[LB2:.+]] = #llvm.di_lexical_block_file<scope = #{{.*}}, file = #{{.*}}, discriminator = 1>
; CHECK-DAG: #[[LOC0]] = loc(fused<#[[LB0]]>[
; CHECK-DAG: #[[LOC1]] = loc(fused<#[[LB1]]>[
; CHECK-DAG: #[[LOC2]] = loc(fused<#[[LB2]]>[

!llvm.dbg.cu = !{!1}
!llvm.module.flags = !{!0}
!0 = !{i32 2, !"Debug Info Version", i32 3}
!1 = distinct !DICompileUnit(language: DW_LANG_C, file: !2)
!2 = !DIFile(filename: "debug-info.ll", directory: "/")
!3 = distinct !DISubprogram(name: "distinct_lexical_block_files", scope: !2, file: !2, spFlags: DISPFlagDefinition, unit: !1)
!4 = distinct !DILexicalBlockFile(scope: !3, file: !2, discriminator: 1)
!5 = distinct !DILexicalBlockFile(scope: !3, file: !2, discriminator: 1)
!6 = !DILocation(line: 1, column: 2, scope: !4)
!7 = !DILocation(line: 1, column: 2, scope: !5)
!8 = !DILexicalBlockFile(scope: !3, file: !2, discriminator: 1)
!9 = !DILocation(line: 1, column: 2, scope: !8)

