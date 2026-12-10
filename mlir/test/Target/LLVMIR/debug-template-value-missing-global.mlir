// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// A template value parameter whose global is not in the module is written
// without a value.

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
#gone = #llvm.di_template_value_parameter<
  tag = DW_TAG_template_value_parameter, name = "P", type = #ptr,
  global = "_ZL4gone"
>
#spType = #llvm.di_subroutine_type<callingConvention = DW_CC_normal>
#sp = #llvm.di_subprogram<
  id = distinct[1]<>, compileUnit = #cu, scope = #file, name = "f",
  linkageName = "_Z1fv", file = #file, line = 1, scopeLine = 1,
  subprogramFlags = "Definition", type = #spType, templateParams = [#gone]
>

// CHECK: define void @_Z1fv() !dbg ![[SP:[0-9]+]]
llvm.func @_Z1fv() {
  llvm.return
} loc(fused<#sp>["t.cpp":1:1])

// CHECK-DAG: ![[SP]] = distinct !DISubprogram(name: "f", {{.*}}templateParams: ![[PARAMS:[0-9]+]]
// CHECK-DAG: ![[PARAMS]] = !{![[P:[0-9]+]]}
// CHECK-DAG: ![[P]] = !DITemplateValueParameter(name: "P", type: !{{[0-9]+}}, value: null)
