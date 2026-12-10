// RUN: mlir-opt %s --pass-pipeline="builtin.module(llvm.func(mem2reg{region-simplify=false}))" --split-input-file | FileCheck %s
// RUN: mlir-opt %s --pass-pipeline="builtin.module(llvm.func(sroa))" --split-input-file | FileCheck %s --check-prefix=SROA

// A memcpy or memmove of a constant length into or out of a slot of a
// scalable vector type. Its size has no fixed value to compare with the
// length, so the slot stays in memory instead of stopping with a fatal
// error.

// CHECK-LABEL: llvm.func @scalable_slot_memcpy_in
// SROA-LABEL: llvm.func @scalable_slot_memcpy_in
llvm.func @scalable_slot_memcpy_in(%src: !llvm.ptr) -> vector<[4]xi32> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  %len = llvm.mlir.constant(16 : i32) : i32
  // CHECK: llvm.alloca %{{.*}} x vector<[4]xi32>
  %1 = llvm.alloca %0 x vector<[4]xi32> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  // CHECK: "llvm.intr.memcpy"
  "llvm.intr.memcpy"(%1, %src, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i32) -> ()
  %2 = llvm.load %1 {alignment = 16 : i64} : !llvm.ptr -> vector<[4]xi32>
  llvm.return %2 : vector<[4]xi32>
}

// -----

// CHECK-LABEL: llvm.func @scalable_slot_memmove_in
// SROA-LABEL: llvm.func @scalable_slot_memmove_in
llvm.func @scalable_slot_memmove_in(%arg: vector<[4]xi32>, %src: !llvm.ptr) -> vector<[4]xi32> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  %len = llvm.mlir.constant(16 : i32) : i32
  // CHECK: llvm.alloca %{{.*}} x vector<[4]xi32>
  %1 = llvm.alloca %0 x vector<[4]xi32> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 16 : i64} : vector<[4]xi32>, !llvm.ptr
  // CHECK: "llvm.intr.memmove"
  "llvm.intr.memmove"(%1, %src, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i32) -> ()
  %2 = llvm.load %1 {alignment = 16 : i64} : !llvm.ptr -> vector<[4]xi32>
  llvm.return %2 : vector<[4]xi32>
}

// -----

// CHECK-LABEL: llvm.func @scalable_slot_memcpy_out
// SROA-LABEL: llvm.func @scalable_slot_memcpy_out
llvm.func @scalable_slot_memcpy_out(%arg: vector<[4]xi32>, %dst: !llvm.ptr) {
  %0 = llvm.mlir.constant(1 : i32) : i32
  %len = llvm.mlir.constant(16 : i32) : i32
  // CHECK: llvm.alloca %{{.*}} x vector<[4]xi32>
  %1 = llvm.alloca %0 x vector<[4]xi32> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  llvm.store %arg, %1 {alignment = 16 : i64} : vector<[4]xi32>, !llvm.ptr
  // CHECK: "llvm.intr.memcpy"
  "llvm.intr.memcpy"(%dst, %1, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i32) -> ()
  llvm.return
}

// -----

// SROA compares the size of an access with the size of a subslot. A
// scalable access has no fixed size, so the slot is not split.

// CHECK-LABEL: llvm.func @struct_slot_scalable_load
// SROA-LABEL: llvm.func @struct_slot_scalable_load
llvm.func @struct_slot_scalable_load() -> vector<[4]xi32> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // SROA: llvm.alloca %{{.*}} x !llvm.struct<"foo", (i32, i32)>
  %1 = llvm.alloca %0 x !llvm.struct<"foo", (i32, i32)> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  // SROA: llvm.load %{{.*}} : !llvm.ptr -> vector<[4]xi32>
  %2 = llvm.load %1 {alignment = 16 : i64} : !llvm.ptr -> vector<[4]xi32>
  llvm.return %2 : vector<[4]xi32>
}

// -----

// CHECK-LABEL: llvm.func @struct_slot_scalable_store
// SROA-LABEL: llvm.func @struct_slot_scalable_store
llvm.func @struct_slot_scalable_store(%arg: vector<[4]xi32>) {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // SROA: llvm.alloca %{{.*}} x !llvm.struct<"bar", (i32, i32)>
  %1 = llvm.alloca %0 x !llvm.struct<"bar", (i32, i32)> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  // SROA: llvm.store %{{.*}} : vector<[4]xi32>, !llvm.ptr
  llvm.store %arg, %1 {alignment = 16 : i64} : vector<[4]xi32>, !llvm.ptr
  llvm.return
}

// -----

// CHECK-LABEL: llvm.func @struct_slot_gep_scalable_load
// SROA-LABEL: llvm.func @struct_slot_gep_scalable_load
llvm.func @struct_slot_gep_scalable_load() -> vector<[4]xi32> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // SROA: llvm.alloca %{{.*}} x !llvm.struct<"baz", (i32, i32)>
  %1 = llvm.alloca %0 x !llvm.struct<"baz", (i32, i32)> {alignment = 16 : i64} : (i32) -> !llvm.ptr
  %2 = llvm.getelementptr %1[0, 1] : (!llvm.ptr) -> !llvm.ptr, !llvm.struct<"baz", (i32, i32)>
  // SROA: llvm.load %{{.*}} : !llvm.ptr -> vector<[4]xi32>
  %3 = llvm.load %2 {alignment = 4 : i64} : !llvm.ptr -> vector<[4]xi32>
  llvm.return %3 : vector<[4]xi32>
}

// -----

// The bound check of a memset or memcpy asks for the slot size only when
// the length is constant. A struct that mixes fixed and scalable members has
// no size at all, so asking first would fail an assertion.

// CHECK-LABEL: llvm.func @mixed_struct_memset_dynamic
// SROA-LABEL: llvm.func @mixed_struct_memset_dynamic
llvm.func @mixed_struct_memset_dynamic(%v: i8, %n: i64) {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK: llvm.alloca %{{.*}} x !llvm.struct<(i32, vector<[4]xi32>)>
  // SROA: llvm.alloca %{{.*}} x !llvm.struct<(i32, vector<[4]xi32>)>
  %1 = llvm.alloca %0 x !llvm.struct<(i32, vector<[4]xi32>)> : (i32) -> !llvm.ptr
  // SROA: "llvm.intr.memset"
  "llvm.intr.memset"(%1, %v, %n) <{isVolatile = false}> : (!llvm.ptr, i8, i64) -> ()
  llvm.return
}

// -----

// A tuple of scalable vectors, as in `svint32x2_t`, has a scalable size, so
// SROA does not split it for a constant-length memset or memcpy.

// CHECK-LABEL: llvm.func @tuple_slot_memset
// SROA-LABEL: llvm.func @tuple_slot_memset
llvm.func @tuple_slot_memset(%v: i8) {
  %0 = llvm.mlir.constant(1 : i32) : i32
  %len = llvm.mlir.constant(16 : i64) : i64
  // SROA: llvm.alloca %{{.*}} x !llvm.struct<(vector<[4]xi32>, vector<[4]xi32>)>
  %1 = llvm.alloca %0 x !llvm.struct<(vector<[4]xi32>, vector<[4]xi32>)> : (i32) -> !llvm.ptr
  // SROA: "llvm.intr.memset"
  "llvm.intr.memset"(%1, %v, %len) <{isVolatile = false}> : (!llvm.ptr, i8, i64) -> ()
  llvm.return
}

// -----

// CHECK-LABEL: llvm.func @tuple_slot_memcpy_sroa
// SROA-LABEL: llvm.func @tuple_slot_memcpy_sroa
llvm.func @tuple_slot_memcpy_sroa(%src: !llvm.ptr) {
  %0 = llvm.mlir.constant(1 : i32) : i32
  %len = llvm.mlir.constant(16 : i64) : i64
  // CHECK: llvm.alloca %{{.*}} x !llvm.struct<(vector<[4]xi32>, vector<[4]xi32>)>
  // SROA: llvm.alloca %{{.*}} x !llvm.struct<(vector<[4]xi32>, vector<[4]xi32>)>
  %1 = llvm.alloca %0 x !llvm.struct<(vector<[4]xi32>, vector<[4]xi32>)> : (i32) -> !llvm.ptr
  // SROA: "llvm.intr.memcpy"
  "llvm.intr.memcpy"(%1, %src, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i64) -> ()
  llvm.return
}

// -----

// mem2reg keeps a scalable tuple, an `svcount` slot and a slot written by
// `memcpy.inline` in memory.

// CHECK-LABEL: llvm.func @tuple_slot_memcpy_in
// SROA-LABEL: llvm.func @tuple_slot_memcpy_in
llvm.func @tuple_slot_memcpy_in(%src: !llvm.ptr) -> !llvm.struct<(vector<[4]xi32>, vector<[4]xi32>)> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  %len = llvm.mlir.constant(32 : i64) : i64
  // CHECK: llvm.alloca %{{.*}} x !llvm.struct<(vector<[4]xi32>, vector<[4]xi32>)>
  // SROA: llvm.alloca %{{.*}} x !llvm.struct<(vector<[4]xi32>, vector<[4]xi32>)>
  %1 = llvm.alloca %0 x !llvm.struct<(vector<[4]xi32>, vector<[4]xi32>)> : (i32) -> !llvm.ptr
  // CHECK: "llvm.intr.memcpy"
  "llvm.intr.memcpy"(%1, %src, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i64) -> ()
  %2 = llvm.load %1 : !llvm.ptr -> !llvm.struct<(vector<[4]xi32>, vector<[4]xi32>)>
  llvm.return %2 : !llvm.struct<(vector<[4]xi32>, vector<[4]xi32>)>
}

// -----

// CHECK-LABEL: llvm.func @svcount_slot_memcpy_in
// SROA-LABEL: llvm.func @svcount_slot_memcpy_in
llvm.func @svcount_slot_memcpy_in(%src: !llvm.ptr) -> !llvm.target<"aarch64.svcount"> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  %len = llvm.mlir.constant(2 : i64) : i64
  // CHECK: llvm.alloca %{{.*}} x !llvm.target<"aarch64.svcount">
  %1 = llvm.alloca %0 x !llvm.target<"aarch64.svcount"> : (i32) -> !llvm.ptr
  // CHECK: "llvm.intr.memcpy"
  "llvm.intr.memcpy"(%1, %src, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i64) -> ()
  %2 = llvm.load %1 : !llvm.ptr -> !llvm.target<"aarch64.svcount">
  llvm.return %2 : !llvm.target<"aarch64.svcount">
}

// -----

// CHECK-LABEL: llvm.func @scalable_slot_memcpy_inline
// SROA-LABEL: llvm.func @scalable_slot_memcpy_inline
llvm.func @scalable_slot_memcpy_inline(%src: !llvm.ptr) -> vector<[4]xi32> {
  %0 = llvm.mlir.constant(1 : i32) : i32
  // CHECK: llvm.alloca %{{.*}} x vector<[4]xi32>
  %1 = llvm.alloca %0 x vector<[4]xi32> : (i32) -> !llvm.ptr
  // CHECK: "llvm.intr.memcpy.inline"
  "llvm.intr.memcpy.inline"(%1, %src) <{isVolatile = false, len = 16 : i64}> : (!llvm.ptr, !llvm.ptr) -> ()
  %2 = llvm.load %1 : !llvm.ptr -> vector<[4]xi32>
  llvm.return %2 : vector<[4]xi32>
}
