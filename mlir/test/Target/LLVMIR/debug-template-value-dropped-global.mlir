// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// A template value parameter naming a global that
// `llvm.dbg.dropped_template_value_globals` lists is written without a value,
// though the module has the global, and distinct, as LLVM makes a uniqued
// node whose constant operand is deleted; one naming another global keeps
// its value.

#file = #llvm.di_file<"t.cpp" in "/src">
#cu = #llvm.di_compile_unit<
  id = distinct[0]<>, sourceLanguage = DW_LANG_C_plus_plus_14, file = #file,
  isOptimized = true, emissionKind = Full
>
#int = #llvm.di_basic_type<
  tag = DW_TAG_base_type, name = "int", sizeInBits = 32,
  encoding = DW_ATE_signed
>
#ptr = #llvm.di_derived_type<
  tag = DW_TAG_pointer_type, baseType = #int, sizeInBits = 64
>
#dropped = #llvm.di_template_value_parameter<
  tag = DW_TAG_template_value_parameter, name = "P", type = #ptr,
  global = "_ZL7dropped"
>
#kept = #llvm.di_template_value_parameter<
  tag = DW_TAG_template_value_parameter, name = "Q", type = #ptr,
  global = "_ZL4kept"
>
#spType = #llvm.di_subroutine_type<callingConvention = DW_CC_normal>
#sp = #llvm.di_subprogram<
  id = distinct[1]<>, compileUnit = #cu, scope = #file, name = "f",
  linkageName = "_Z1fv", file = #file, line = 1, scopeLine = 1,
  subprogramFlags = "Definition", type = #spType,
  templateParams = [#dropped, #kept]
>

module attributes {llvm.dbg.dropped_template_value_globals = ["_ZL7dropped"]} {
  llvm.func internal @_ZL7dropped(%arg0: i32) {
    llvm.return
  }
  llvm.func internal @_ZL4kept() {
    llvm.return
  }
  // CHECK: define void @_Z1fv() !dbg ![[SP:[0-9]+]]
  llvm.func @_Z1fv() {
    llvm.return
  } loc(fused<#sp>["t.cpp":1:1])
}

// CHECK-DAG: ![[SP]] = distinct !DISubprogram(name: "f", {{.*}}templateParams: ![[PARAMS:[0-9]+]]
// CHECK-DAG: ![[PARAMS]] = !{![[P:[0-9]+]], ![[Q:[0-9]+]]}
// CHECK-DAG: ![[P]] = distinct !DITemplateValueParameter(name: "P", type: !{{[0-9]+}}, value: null)
// CHECK-DAG: ![[Q]] = !DITemplateValueParameter(name: "Q", type: !{{[0-9]+}}, value: ptr @_ZL4kept)
