// RUN: mlir-opt %s --pass-pipeline="builtin.module(llvm.func(mem2reg{region-simplify=false}))" --split-input-file | FileCheck %s

// A slot of a scalable vector type that is accessed only with its own type
// needs no conversion and is promoted. mem2reg must not ask for the fixed
// size of a scalable type: that is a fatal error, also without assertions.

// CHECK-LABEL: llvm.func @scalable_slot_same_type
// CHECK-SAME: (%[[ARG:.*]]: vector<[4]xi32>)
llvm.func @scalable_slot_same_type(%arg: vector<[4]xi32>) -> vector<[4]xi32> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK-NOT: llvm.alloca
  %1 = llvm.alloca %0 x vector<[4]xi32> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 16 : i64} : vector<[4]xi32>, !llvm.ptr
  %2 = llvm.load %1 {alignment = 16 : i64} : !llvm.ptr -> vector<[4]xi32>
  // CHECK: llvm.return %[[ARG]]
  llvm.return %2 : vector<[4]xi32>
}

// -----

// CHECK-LABEL: llvm.func @scalable_slot_branch
// CHECK-SAME: (%{{.*}}: i1, %[[A:.*]]: vector<[4]xi32>, %[[B:.*]]: vector<[4]xi32>)
llvm.func @scalable_slot_branch(%c: i1, %a: vector<[4]xi32>, %b: vector<[4]xi32>) -> vector<[4]xi32> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK-NOT: llvm.alloca
  %1 = llvm.alloca %0 x vector<[4]xi32> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  llvm.store %a, %1 {alignment = 16 : i64} : vector<[4]xi32>, !llvm.ptr
  llvm.cond_br %c, ^bb1, ^bb2
^bb1:
  llvm.store %b, %1 {alignment = 16 : i64} : vector<[4]xi32>, !llvm.ptr
  llvm.br ^bb2
// CHECK: ^[[JOIN:.*]](%[[V:.*]]: vector<[4]xi32>):
^bb2:
  %2 = llvm.load %1 {alignment = 16 : i64} : !llvm.ptr -> vector<[4]xi32>
  // CHECK: llvm.return %[[V]]
  llvm.return %2 : vector<[4]xi32>
}

// -----

// A scalable slot accessed with another type stays in memory.

// CHECK-LABEL: llvm.func @scalable_slot_other_type
llvm.func @scalable_slot_other_type(%arg: vector<[4]xi32>) -> vector<[2]xi64> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK: llvm.alloca %{{.*}} x vector<[4]xi32>
  %1 = llvm.alloca %0 x vector<[4]xi32> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 16 : i64} : vector<[4]xi32>, !llvm.ptr
  // CHECK: llvm.load %{{.*}} : !llvm.ptr -> vector<[2]xi64>
  %2 = llvm.load %1 {alignment = 16 : i64} : !llvm.ptr -> vector<[2]xi64>
  llvm.return %2 : vector<[2]xi64>
}

// -----

// Integers of one byte size can have different bit sizes. A conversion
// would truncate to a wider integer or extend to a narrower one, so such a
// slot stays in memory.

// CHECK-LABEL: llvm.func @i1_slot_i8_load
llvm.func @i1_slot_i8_load(%arg: i1) -> i8 {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK: llvm.alloca %{{.*}} x i1
  %1 = llvm.alloca %0 x i1 {alignment = 1 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 1 : i64} : i1, !llvm.ptr
  // CHECK: llvm.load %{{.*}} : !llvm.ptr -> i8
  %2 = llvm.load %1 {alignment = 1 : i64} : !llvm.ptr -> i8
  // CHECK-NOT: llvm.trunc
  llvm.return %2 : i8
}

// -----

// CHECK-LABEL: llvm.func @i7_slot_i8_store
llvm.func @i7_slot_i8_store(%arg: i8) -> i7 {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK: llvm.alloca %{{.*}} x i7
  %1 = llvm.alloca %0 x i7 {alignment = 1 : i64} : (i32) -> !llvm.ptr
  // CHECK: llvm.store %{{.*}} : i8, !llvm.ptr
  llvm.store %arg, %1 {alignment = 1 : i64} : i8, !llvm.ptr
  %2 = llvm.load %1 {alignment = 1 : i64} : !llvm.ptr -> i7
  // CHECK-NOT: llvm.zext
  llvm.return %2 : i7
}

// -----

// CHECK-LABEL: llvm.func @i9_slot_i16_load
llvm.func @i9_slot_i16_load(%arg: i9) -> i16 {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK: llvm.alloca %{{.*}} x i9
  %1 = llvm.alloca %0 x i9 {alignment = 2 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 2 : i64} : i9, !llvm.ptr
  // CHECK: llvm.load %{{.*}} : !llvm.ptr -> i16
  %2 = llvm.load %1 {alignment = 2 : i64} : !llvm.ptr -> i16
  // CHECK-NOT: llvm.trunc
  llvm.return %2 : i16
}

// -----

// Conversions that keep within the bit sizes are still built.

// CHECK-LABEL: llvm.func @i8_slot_i1_store
// CHECK-SAME: (%[[ARG:.*]]: i1)
llvm.func @i8_slot_i1_store(%arg: i1) -> i8 {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK-NOT: llvm.alloca
  %1 = llvm.alloca %0 x i8 {alignment = 1 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 1 : i64} : i1, !llvm.ptr
  %2 = llvm.load %1 {alignment = 1 : i64} : !llvm.ptr -> i8
  // CHECK: llvm.zext %[[ARG]] : i1 to i8
  llvm.return %2 : i8
}

// -----

// CHECK-LABEL: llvm.func @i16_slot_i9_load
// CHECK-SAME: (%[[ARG:.*]]: i16)
llvm.func @i16_slot_i9_load(%arg: i16) -> i9 {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK-NOT: llvm.alloca
  %1 = llvm.alloca %0 x i16 {alignment = 2 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 2 : i64} : i16, !llvm.ptr
  %2 = llvm.load %1 {alignment = 2 : i64} : !llvm.ptr -> i9
  // CHECK: %[[T:.*]] = llvm.trunc %[[ARG]] : i16 to i9
  // CHECK: llvm.return %[[T]]
  llvm.return %2 : i9
}
