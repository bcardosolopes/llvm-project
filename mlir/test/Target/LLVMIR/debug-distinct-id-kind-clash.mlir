// RUN: mlir-translate -mlir-to-llvmir --split-input-file %s | FileCheck %s

// Debug nodes of different kinds that share one distinct id are each written
// as their own distinct node.

#file = #llvm.di_file<"a.c" in "">
#cu = #llvm.di_compile_unit<
  id = distinct[0]<>, sourceLanguage = DW_LANG_C, file = #file,
  isOptimized = false, emissionKind = Full
>
#sp = #llvm.di_subprogram<
  id = distinct[1]<>, compileUnit = #cu, scope = #file, name = "block",
  file = #file, line = 1, subprogramFlags = Definition
>
#blk = #llvm.di_lexical_block<
  scope = #sp, file = #file, line = 2, column = 3, id = distinct[1]<>
>
#var = #llvm.di_local_variable<scope = #blk, name = "x", file = #file, line = 2>

// CHECK-LABEL: define void @block()
// CHECK-DAG: !DILocalVariable(name: "x", scope: ![[BLK:[0-9]+]]
// CHECK-DAG: ![[BLK]] = distinct !DILexicalBlock(scope: ![[SP:[0-9]+]], file: !{{[0-9]+}}, line: 2, column: 3)
// CHECK-DAG: ![[SP]] = distinct !DISubprogram(name: "block"
llvm.func @block() {
  %0 = llvm.mlir.constant(1 : i32) : i32
  llvm.intr.dbg.value #var = %0 : i32 loc(#l2)
  llvm.return loc(#l2)
} loc(#l1)
#l0 = loc("a.c":1:1)
#l1 = loc(fused<#sp>[#l0])
#l3 = loc("a.c":2:3)
#l2 = loc(fused<#blk>[#l3])

// -----

#file = #llvm.di_file<"a.c" in "">
#cu = #llvm.di_compile_unit<
  id = distinct[0]<>, sourceLanguage = DW_LANG_C, file = #file,
  isOptimized = false, emissionKind = Full
>
#ct = #llvm.di_composite_type<
  tag = DW_TAG_structure_type, name = "S", file = #file, id = distinct[1]<>
>
#sp = #llvm.di_subprogram<
  id = distinct[1]<>, compileUnit = #cu, scope = #ct, name = "member",
  file = #file, line = 1, subprogramFlags = Definition
>

// CHECK-LABEL: define void @member()
// CHECK-DAG: distinct !DISubprogram(name: "member", scope: ![[CT:[0-9]+]]
// CHECK-DAG: ![[CT]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "S"
llvm.func @member() {
  llvm.return loc(#l1)
} loc(#l1)
#l0 = loc("a.c":1:1)
#l1 = loc(fused<#sp>[#l0])

// -----

#file = #llvm.di_file<"a.c" in "">
#cu = #llvm.di_compile_unit<
  id = distinct[0]<>, sourceLanguage = DW_LANG_C, file = #file,
  isOptimized = false, emissionKind = Full
>
#sp = #llvm.di_subprogram<
  id = distinct[1]<>, compileUnit = #cu, scope = #file, name = "local",
  file = #file, line = 1, subprogramFlags = Definition
>
#ct = #llvm.di_composite_type<
  tag = DW_TAG_structure_type, name = "L", file = #file, scope = #sp,
  id = distinct[1]<>
>
#var = #llvm.di_local_variable<
  scope = #sp, name = "y", file = #file, line = 2, type = #ct
>

// CHECK-LABEL: define void @local()
// CHECK-DAG: !DILocalVariable(name: "y", scope: ![[SP:[0-9]+]], file: !{{[0-9]+}}, line: 2, type: ![[CT:[0-9]+]])
// CHECK-DAG: ![[SP]] = distinct !DISubprogram(name: "local"
// CHECK-DAG: ![[CT]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "L", scope: ![[SP]]
llvm.func @local() {
  %0 = llvm.mlir.constant(1 : i32) : i32
  llvm.intr.dbg.value #var = %0 : i32 loc(#l1)
  llvm.return loc(#l1)
} loc(#l1)
#l0 = loc("a.c":1:1)
#l1 = loc(fused<#sp>[#l0])

// -----

#file = #llvm.di_file<"a.c" in "">
#cu = #llvm.di_compile_unit<
  id = distinct[0]<>, sourceLanguage = DW_LANG_C, file = #file,
  isOptimized = false, emissionKind = Full
>
#ct = #llvm.di_composite_type<
  tag = DW_TAG_structure_type, name = "C", file = #file, id = distinct[1]<>
>
#decl = #llvm.di_subprogram<
  id = distinct[1]<>, scope = #ct, name = "method", file = #file, line = 1
>
#sp = #llvm.di_subprogram<
  id = distinct[2]<>, compileUnit = #cu, scope = #ct, name = "method",
  file = #file, line = 1, subprogramFlags = Definition, declaration = #decl
>

// CHECK-LABEL: define void @method()
// CHECK-DAG: distinct !DISubprogram(name: "method", scope: ![[CT:[0-9]+]], {{.*}}declaration: ![[DECL:[0-9]+]])
// CHECK-DAG: ![[CT]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "C"
// CHECK-DAG: ![[DECL]] = distinct !DISubprogram(name: "method", scope: ![[CT]]
llvm.func @method() {
  llvm.return loc(#l1)
} loc(#l1)
#l0 = loc("a.c":1:1)
#l1 = loc(fused<#sp>[#l0])
