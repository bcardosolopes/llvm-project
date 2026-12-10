// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// A debug record names values that do not dominate it (as LLVM allows when a
// record is cloned into another block) through `llvm.dbg_location_refs`; the
// export writes the named value in place of the placeholder operand.

#file = #llvm.di_file<"a.c" in "/">
#cu = #llvm.di_compile_unit<id = distinct[0]<>, sourceLanguage = DW_LANG_C99,
  file = #file, isOptimized = true, emissionKind = Full>
#int = #llvm.di_basic_type<tag = DW_TAG_base_type, name = "int",
  sizeInBits = 32, encoding = DW_ATE_signed>
#sub = #llvm.di_subprogram<id = distinct[1]<>, compileUnit = #cu,
  scope = #file, name = "f", file = #file, subprogramFlags = Definition>
#var = #llvm.di_local_variable<scope = #sub, name = "v", file = #file,
  type = #int>
#loc = loc(fused<#sub>["a.c":1:1])

// CHECK-LABEL: define i32 @f(
// CHECK: [[ADD:%.*]] = add i32 %0, 1
// CHECK: [[PHI:%.*]] = phi i32
// CHECK: call void @g()
// CHECK-NEXT: #dbg_value(i32 [[ADD]], ![[VAR:[0-9]+]], !DIExpression(),
// CHECK-NEXT: #dbg_value(i32 [[PHI]], ![[VAR]], !DIExpression(),
// CHECK-NEXT: #dbg_value(i32 %0, ![[VAR]], !DIExpression(),
llvm.func @g()
llvm.func @f(%x: i32, %c: i1) -> i32 {
  %one = llvm.mlir.constant(1 : i32) : i32
  %undef = llvm.mlir.undef : i32
  llvm.cond_br %c, ^bb1, ^bb3
^bb1:
  %a = llvm.add %x, %one {llvm.dbg_location_def = 7 : i64} : i32
  llvm.br ^bb2(%a : i32)
^bb2(%p: i32):
  "llvm.return"(%p) {llvm.dbg_location_arg_defs = array<i64: 8, 0>} : (i32) -> ()
^bb3:
  llvm.call @g() : () -> () loc(#loc)
  llvm.intr.dbg.value #var = %undef : i32 {llvm.dbg_location_refs = array<i64: 7>} loc(#loc)
  llvm.intr.dbg.value #var = %undef : i32 {llvm.dbg_location_refs = array<i64: 8>} loc(#loc)
  llvm.intr.dbg.value #var = %x : i32 {llvm.dbg_location_refs = array<i64: -1>} loc(#loc)
  llvm.return %one : i32
}
