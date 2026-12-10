// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s \
// RUN:   | FileCheck %s

// A function marked `llvm.subprogram_nocall` (an interprocedural pass changed
// its signature) gets a subprogram whose type is called with DW_CC_nocall, as
// LLVM's DeadArgumentElimination replaces the type of the subprogram node.
// The subroutine type the other subprogram shares stays.

// CHECK: define internal void @f(i32 %0) !dbg ![[F:[0-9]+]]
// CHECK: define internal void @g(i32 %0) !dbg ![[G:[0-9]+]]
// CHECK-DAG: ![[F]] = distinct !DISubprogram(name: "f", {{.*}}type: ![[NOCALL:[0-9]+]]
// CHECK-DAG: ![[NOCALL]] = !DISubroutineType(cc: DW_CC_nocall, types: ![[TYPES:[0-9]+]])
// CHECK-DAG: ![[G]] = distinct !DISubprogram(name: "g", {{.*}}type: ![[NORMAL:[0-9]+]]
// CHECK-DAG: ![[NORMAL]] = !DISubroutineType(types: ![[TYPES]])

#di_basic_type = #llvm.di_basic_type<tag = DW_TAG_base_type, name = "int", sizeInBits = 32, encoding = DW_ATE_signed>
#di_file = #llvm.di_file<"a.c" in "/">
#di_null_type = #llvm.di_null_type
#di_compile_unit = #llvm.di_compile_unit<id = distinct[0]<>, sourceLanguage = DW_LANG_C11, file = #di_file, isOptimized = false, emissionKind = Full>
#di_subroutine_type = #llvm.di_subroutine_type<types = #di_null_type, #di_basic_type>
#di_subprogram_f = #llvm.di_subprogram<id = distinct[1]<>, compileUnit = #di_compile_unit, scope = #di_file, name = "f", file = #di_file, line = 1, subprogramFlags = "LocalToUnit|Definition", type = #di_subroutine_type>
#di_subprogram_g = #llvm.di_subprogram<id = distinct[2]<>, compileUnit = #di_compile_unit, scope = #di_file, name = "g", file = #di_file, line = 2, subprogramFlags = "LocalToUnit|Definition", type = #di_subroutine_type>
#loc1 = loc("a.c":1:0)
#loc2 = loc("a.c":2:0)

module {
  llvm.func internal @f(%arg0: i32) attributes {llvm.subprogram_nocall} {
    llvm.return loc(fused<#di_subprogram_f>[#loc1])
  } loc(fused<#di_subprogram_f>[#loc1])
  llvm.func internal @g(%arg0: i32) {
    llvm.return loc(fused<#di_subprogram_g>[#loc2])
  } loc(fused<#di_subprogram_g>[#loc2])
}
