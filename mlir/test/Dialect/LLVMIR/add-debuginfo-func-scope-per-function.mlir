// RUN: mlir-opt %s --pass-pipeline="builtin.module(ensure-debug-info-scope-on-llvm-func{per-function-compile-unit=true})" --mlir-print-debuginfo | FileCheck %s

// With per-function-compile-unit, a function whose location is fused with a
// compile unit gets a subprogram in that unit and loses the fused unit; one
// with atom groups in its locations gets key instructions; a function
// without a unit, and the module, keep their locations.

// CHECK-LABEL: llvm.func @in_unit()
// CHECK: } loc(#[[$IN:loc[0-9]*]])
// CHECK-LABEL: llvm.func @key_instructions()
// CHECK: } loc(#[[$KEY:loc[0-9]*]])
// CHECK-LABEL: llvm.func @no_unit()
// CHECK: } loc(#[[$NONE:loc[0-9]*]])
// CHECK-DAG: #di_compile_unit = #llvm.di_compile_unit<id = distinct[0]<>, sourceLanguage = DW_LANG_C_plus_plus_14, file = #di_file, producer = "test", isOptimized = true, emissionKind = Full>
// CHECK-DAG: #[[SP_IN:di_subprogram[0-9]*]] = #llvm.di_subprogram<id = distinct[{{.*}}]<>, compileUnit = #di_compile_unit, scope = #{{.*}}, name = "in_unit", linkageName = "in_unit", file = #{{.*}}, line = 2, scopeLine = 2, subprogramFlags = "Definition|Optimized", type = #di_subroutine_type>
// CHECK-DAG: #[[SP_KEY:di_subprogram[0-9]*]] = #llvm.di_subprogram<id = distinct[{{.*}}]<>, compileUnit = #di_compile_unit, scope = #{{.*}}, name = "key_instructions", {{.*}}keyInstructions = true>
// CHECK-DAG: #[[$NONE]] = loc("b.c":2:1)
// CHECK-DAG: #[[$IN]] = loc(fused<#[[SP_IN]]>[#{{loc[0-9]*}}])
// CHECK-DAG: #[[$KEY]] = loc(fused<#[[SP_KEY]]>[#{{loc[0-9]*}}])
// CHECK-NOT: fused<#di_compile_unit>

#file = #llvm.di_file<"a.cpp" in "/src">
#cu = #llvm.di_compile_unit<id = distinct[0]<>, sourceLanguage = DW_LANG_C_plus_plus_14, file = #file, producer = "test", isOptimized = true, emissionKind = Full>
module {
  llvm.func @in_unit() {
    llvm.return loc("a.cpp":3:3)
  } loc(fused<#cu>["a.cpp":2:1])
  llvm.func @key_instructions() {
    llvm.return loc(fused<{llvm.di_atom_group = 1 : i64, llvm.di_atom_rank = 1 : i8}>["a.cpp":6:3])
  } loc(fused<#cu>["a.cpp":5:1])
  llvm.func @no_unit() {
    llvm.return loc("b.c":3:3)
  } loc("b.c":2:1)
} loc("a.cpp":0:0)
