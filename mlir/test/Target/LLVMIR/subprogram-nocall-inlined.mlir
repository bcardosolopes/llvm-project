// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s \
// RUN:   | FileCheck %s
// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s \
// RUN:   | FileCheck %s --check-prefix=GONE

// The module's `llvm.subprogram_nocall` lists subprograms whose functions an
// interprocedural pass changed (LLVM's DeadArgumentElimination) and a later
// pass inlined everywhere and deleted. Only the scopes of their inlined
// copies name them; LLVM changed the subprogram node itself, so it is called
// with DW_CC_nocall there too. The other subprogram's type stays. A listed
// subprogram nothing names (`gone`) is not made: made, it would be listed in
// `!llvm.di_distinct_ids` and carried into the output.

// CHECK: define void @g(i32 %0) !dbg ![[G:[0-9]+]]
// CHECK-DAG: ![[G]] = distinct !DISubprogram(name: "g", {{.*}}type: ![[NORMAL:[0-9]+]]
// CHECK-DAG: ![[NORMAL]] = !DISubroutineType(types: ![[TYPES:[0-9]+]])
// CHECK-DAG: !DILocation(line: 1, column: 2, scope: ![[F:[0-9]+]], inlinedAt:
// CHECK-DAG: ![[F]] = distinct !DISubprogram(name: "f", {{.*}}type: ![[NOCALL:[0-9]+]]
// CHECK-DAG: ![[NOCALL]] = !DISubroutineType(cc: DW_CC_nocall, types: ![[TYPES]])
// GONE-NOT: "gone"

#di_basic_type = #llvm.di_basic_type<tag = DW_TAG_base_type, name = "int", sizeInBits = 32, encoding = DW_ATE_signed>
#di_file = #llvm.di_file<"a.c" in "/">
#di_null_type = #llvm.di_null_type
#di_compile_unit = #llvm.di_compile_unit<id = distinct[0]<>, sourceLanguage = DW_LANG_C11, file = #di_file, isOptimized = true, emissionKind = Full>
#di_subroutine_type = #llvm.di_subroutine_type<types = #di_null_type, #di_basic_type>
#di_subprogram_f = #llvm.di_subprogram<id = distinct[1]<>, compileUnit = #di_compile_unit, scope = #di_file, name = "f", file = #di_file, line = 1, subprogramFlags = "LocalToUnit|Definition|Optimized", type = #di_subroutine_type>
#di_subprogram_g = #llvm.di_subprogram<id = distinct[2]<>, compileUnit = #di_compile_unit, scope = #di_file, name = "g", file = #di_file, line = 4, subprogramFlags = "Definition|Optimized", type = #di_subroutine_type>
#di_subprogram_gone = #llvm.di_subprogram<id = distinct[3]<>, compileUnit = #di_compile_unit, scope = #di_file, name = "gone", file = #di_file, line = 8, subprogramFlags = "LocalToUnit|Definition|Optimized", type = #di_subroutine_type>
#loc_f = loc("a.c":1:2)
#loc_g = loc("a.c":4:0)
#loc_call = loc("a.c":5:3)

module attributes {llvm.subprogram_nocall = [#di_subprogram_f, #di_subprogram_gone], llvm.di_distinct_ids = [distinct[1]<>, distinct[3]<>], llvm.di_distinct_numbers = array<i64: 1, 3>} {
  llvm.func @g(%arg0: i32) {
    llvm.return loc(callsite(fused<#di_subprogram_f>[#loc_f] at fused<#di_subprogram_g>[#loc_call]))
  } loc(fused<#di_subprogram_g>[#loc_g])
}
