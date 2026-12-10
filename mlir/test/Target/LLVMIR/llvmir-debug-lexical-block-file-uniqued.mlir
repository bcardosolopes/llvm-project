// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s | FileCheck %s
// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck --check-prefix=BASE %s

// With -moved-pass-translation, a lexical block file without an id is
// uniqued, as LLVM's discriminator scopes are: its two uses are one node.
// Without it the attribute is one distinct node (BASE), as upstream's export
// makes it.

#file = #llvm.di_file<"foo.mlir" in "/test/">
#cu = #llvm.di_compile_unit<id = distinct[0]<>, sourceLanguage = DW_LANG_C,
 file = #file, isOptimized = true, emissionKind = Full>
#sp = #llvm.di_subprogram<id = distinct[1]<>, compileUnit = #cu,
 scope = #file, name = "uniqued_block_file", file = #file,
 subprogramFlags = "Definition">
#lbf = #llvm.di_lexical_block_file<scope = #sp, file = #file,
 discriminator = 2>
#loc0 = loc(fused<#lbf>["foo.mlir":1:2])
#loc1 = loc(fused<#lbf>["foo.mlir":2:2])
#loc2 = loc(fused<#sp>["foo.mlir":1:1])

// CHECK-LABEL: define i32 @uniqued_block_file(
// CHECK: add i32 {{.*}}, !dbg ![[L0:[0-9]+]]
// CHECK: mul i32 {{.*}}, !dbg ![[L1:[0-9]+]]
// CHECK-DAG: ![[L0]] = !DILocation(line: 1, column: 2, scope: ![[F:[0-9]+]])
// CHECK-DAG: ![[L1]] = !DILocation(line: 2, column: 2, scope: ![[F]])
// CHECK-DAG: ![[F]] = !DILexicalBlockFile({{.*}}discriminator: 2)
// BASE-LABEL: define i32 @uniqued_block_file(
// BASE: add i32 {{.*}}, !dbg ![[L0:[0-9]+]]
// BASE: mul i32 {{.*}}, !dbg ![[L1:[0-9]+]]
// BASE-DAG: ![[L0]] = !DILocation(line: 1, column: 2, scope: ![[F0:[0-9]+]])
// BASE-DAG: ![[L1]] = !DILocation(line: 2, column: 2, scope: ![[F0]])
// BASE-DAG: ![[F0]] = distinct !DILexicalBlockFile({{.*}}discriminator: 2)
llvm.func @uniqued_block_file(%arg0: i32) -> i32 {
  %0 = llvm.add %arg0, %arg0 : i32 loc(#loc0)
  %1 = llvm.mul %0, %arg0 : i32 loc(#loc1)
  llvm.return %1 : i32
} loc(#loc2)
