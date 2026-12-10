// RUN: mlir-opt %s --pass-pipeline="builtin.module(llvm.func(mem2reg{region-simplify=false}))" --split-input-file | FileCheck %s

// mem2reg converts a value between the slot type and an access type through
// an integer of the data layout size. For a vector with a non-power-of-two
// element count, or with elements narrower than a byte, that size is not the
// size LLVM gives the vector, so the bitcast would be invalid LLVM IR. Such a
// slot stays in memory when it is accessed with another type.

// CHECK-LABEL: llvm.func @vec3_slot_vec4_access
// CHECK-SAME: (%[[ARG:.*]]: vector<4xf32>)
llvm.func @vec3_slot_vec4_access(%arg: vector<4xf32>) -> vector<4xf32> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK: %[[SLOT:.*]] = llvm.alloca %{{.*}} x vector<3xf32>
  %1 = llvm.alloca %0 x vector<3xf32> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  // CHECK: llvm.store %[[ARG]], %[[SLOT]]
  llvm.store %arg, %1 {alignment = 16 : i64} : vector<4xf32>, !llvm.ptr
  // CHECK: %[[LOAD:.*]] = llvm.load %[[SLOT]]
  %2 = llvm.load %1 {alignment = 16 : i64} : !llvm.ptr -> vector<4xf32>
  // CHECK-NOT: llvm.bitcast
  // CHECK: llvm.return %[[LOAD]]
  llvm.return %2 : vector<4xf32>
}

// -----

// CHECK-LABEL: llvm.func @vec3_slot_int_load
llvm.func @vec3_slot_int_load(%arg: vector<3xf32>) -> i64 {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK: llvm.alloca %{{.*}} x vector<3xf32>
  %1 = llvm.alloca %0 x vector<3xf32> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 16 : i64} : vector<3xf32>, !llvm.ptr
  // CHECK: llvm.load %{{.*}} : !llvm.ptr -> i64
  %2 = llvm.load %1 {alignment = 16 : i64} : !llvm.ptr -> i64
  // CHECK-NOT: llvm.bitcast
  llvm.return %2 : i64
}

// -----

// CHECK-LABEL: llvm.func @bool_vector_slot_int_store
// CHECK-SAME: (%[[ARG:.*]]: i8)
llvm.func @bool_vector_slot_int_store(%arg: i8) -> vector<8xi1> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK: %[[SLOT:.*]] = llvm.alloca %{{.*}} x vector<8xi1>
  %1 = llvm.alloca %0 x vector<8xi1> {alignment = 1 : i64} : (i32) -> !llvm.ptr
  // CHECK: llvm.store %[[ARG]], %[[SLOT]]
  llvm.store %arg, %1 {alignment = 1 : i64} : i8, !llvm.ptr
  // CHECK: %[[LOAD:.*]] = llvm.load %[[SLOT]]
  %2 = llvm.load %1 {alignment = 1 : i64} : !llvm.ptr -> vector<8xi1>
  // CHECK-NOT: llvm.bitcast
  // CHECK: llvm.return %[[LOAD]]
  llvm.return %2 : vector<8xi1>
}

// -----

// CHECK-LABEL: llvm.func @char3_slot_int_store
llvm.func @char3_slot_int_store(%arg: i32) -> vector<3xi8> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK: llvm.alloca %{{.*}} x vector<3xi8>
  %1 = llvm.alloca %0 x vector<3xi8> {alignment = 4 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 4 : i64} : i32, !llvm.ptr
  %2 = llvm.load %1 {alignment = 4 : i64} : !llvm.ptr -> vector<3xi8>
  // CHECK-NOT: llvm.bitcast
  llvm.return %2 : vector<3xi8>
}

// -----

// A slot that is only accessed with its own type needs no conversion and is
// still promoted.

// CHECK-LABEL: llvm.func @vec3_slot_same_type
// CHECK-SAME: (%[[ARG:.*]]: vector<3xf32>)
llvm.func @vec3_slot_same_type(%arg: vector<3xf32>) -> vector<3xf32> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK-NOT: llvm.alloca
  %1 = llvm.alloca %0 x vector<3xf32> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 16 : i64} : vector<3xf32>, !llvm.ptr
  %2 = llvm.load %1 {alignment = 16 : i64} : !llvm.ptr -> vector<3xf32>
  // CHECK: llvm.return %[[ARG]]
  llvm.return %2 : vector<3xf32>
}

// -----

// A vector whose data layout size is its LLVM size is still converted.

// CHECK-LABEL: llvm.func @vec4_slot_int_store
// CHECK-SAME: (%[[ARG:.*]]: i128)
llvm.func @vec4_slot_int_store(%arg: i128) -> vector<4xf32> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK-NOT: llvm.alloca
  %1 = llvm.alloca %0 x vector<4xf32> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 16 : i64} : i128, !llvm.ptr
  %2 = llvm.load %1 {alignment = 16 : i64} : !llvm.ptr -> vector<4xf32>
  // CHECK: %[[CAST:.*]] = llvm.bitcast %[[ARG]] : i128 to vector<4xf32>
  // CHECK: llvm.return %[[CAST]]
  llvm.return %2 : vector<4xf32>
}
