// RUN: mlir-translate -mlir-to-llvmir -split-input-file %s | FileCheck %s

// Test that !type metadata on external (declaration) llvm.func is exported
// back to LLVM IR, with an integer type id.

// CHECK: declare !type ![[TYPE_INT:[0-9]+]] void @asm_func()
// CHECK-DAG: ![[TYPE_INT]] = !{i64 0, i64 55584342017}
llvm.func @asm_func() attributes {llvm.type_metadata = [{kind = "constant", offset = 0 : i64, typeId = 55584342017 : i64}]}

// -----

// A declaration carrying a string typeId
// should also round-trip out of MLIR.

// CHECK: declare !type ![[TYPE_STR:[0-9]+]] void @decl_with_string_type()
// CHECK-DAG: ![[TYPE_STR]] = !{i64 0, !"_ZTSFvvE"}
llvm.func @decl_with_string_type() attributes {llvm.type_metadata = [{offset = 0 : i64, typeId = "_ZTSFvvE"}]}

// -----

// Multiple !type entries (integer + symbolic) on the same declaration.

// CHECK: declare !type ![[TYPE_C:[0-9]+]] !type ![[TYPE_S:[0-9]+]] void @decl_with_multiple_types()
// CHECK-DAG: ![[TYPE_C]] = !{i64 0, i64 55584342017}
// CHECK-DAG: ![[TYPE_S]] = !{i64 8, !"_ZTSFvvE"}
llvm.func @decl_with_multiple_types() attributes {llvm.type_metadata = [{kind = "constant", offset = 0 : i64, typeId = 55584342017 : i64}, {offset = 8 : i64, typeId = "_ZTSFvvE"}]}

// -----

// Two declarations sharing the same integer type ID export to the same
// MDNode (LLVM constant uniquing produces a single ConstantAsMetadata node
// for the same i64 value, so both functions reference the same !type).

// CHECK: declare !type ![[SHARED:[0-9]+]] void @asm_func_a()
// CHECK: declare !type ![[SHARED]] void @asm_func_b()
// CHECK-DAG: ![[SHARED]] = !{i64 0, i64 55584342017}
llvm.func @asm_func_a() attributes {llvm.type_metadata = [{kind = "constant", offset = 0 : i64, typeId = 55584342017 : i64}]}
llvm.func @asm_func_b() attributes {llvm.type_metadata = [{kind = "constant", offset = 0 : i64, typeId = 55584342017 : i64}]}
