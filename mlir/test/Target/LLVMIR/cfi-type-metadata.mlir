// RUN: mlir-translate -mlir-to-llvmir -split-input-file %s | FileCheck %s

// Test that !type metadata on functions is exported back to LLVM IR.

// CHECK-LABEL: define void @func_with_type_metadata()
// CHECK-SAME: !type ![[TYPE_A:[0-9]+]]
// CHECK-SAME: !type ![[TYPE_B:[0-9]+]]
// CHECK-DAG: ![[TYPE_A]] = !{i64 0, !"_ZTS1A"}
// CHECK-DAG: ![[TYPE_B]] = !{i64 0, !"_ZTS1B"}
llvm.func @func_with_type_metadata() attributes {llvm.type_metadata = [{offset = 0 : i64, typeId = "_ZTS1A"}, {offset = 0 : i64, typeId = "_ZTS1B"}]} {
  llvm.return
}

// -----

// Test that !type metadata on globals is exported back to LLVM IR.

// CHECK: @vtable = {{.*}}!type ![[TYPE_D:[0-9]+]]{{.*}}!type ![[TYPE_E:[0-9]+]]
// CHECK-DAG: ![[TYPE_D]] = !{i64 0, !"_ZTS1D"}
// CHECK-DAG: ![[TYPE_E]] = !{i64 16, !"_ZTS1E"}
llvm.mlir.global external @vtable(dense<0> : tensor<3xi64>) {llvm.type_metadata = [{offset = 0 : i64, typeId = "_ZTS1D"}, {offset = 16 : i64, typeId = "_ZTS1E"}]} : !llvm.array<3 x i64>

// -----

// An offset of another integer type keeps it.

// CHECK: @vtable.0 = {{.*}}!type ![[TYPE_F:[0-9]+]]
// CHECK: ![[TYPE_F]] = !{i32 16, !"_ZTS1F"}
llvm.mlir.global private constant @vtable.0(dense<0> : tensor<3xi64>) {llvm.type_metadata = [{offset = 16 : i32, typeId = "_ZTS1F"}]} : !llvm.array<3 x i64>
