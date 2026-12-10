// RUN: mlir-opt %s --pass-pipeline="builtin.module(llvm.func(mem2reg))" --split-input-file | FileCheck %s
// RUN: mlir-opt %s --pass-pipeline="builtin.module(llvm.func(mem2reg{follow-promotable-chains=true}))" --split-input-file | FileCheck %s

// Memory intrinsics that reach a slot through the no-op pointer operations
// whose uses mem2reg forwards (a zero-index GEP, a bitcast, the
// invariant-group intrinsics). Promotion deletes them, so it must take each
// as the read or the definition of the slot it is, with or without
// follow-promotable-chains.

// A memset through a zero-index GEP defines the slot.
// CHECK-LABEL: llvm.func @memset_through_gep
// CHECK-NOT: llvm.alloca
// CHECK-NOT: "llvm.intr.memset"
// CHECK: %[[V:.*]] = llvm.mlir.constant(707406378 : i32) : i32
// CHECK: llvm.return %[[V]] : i32
llvm.func @memset_through_gep() -> i32 {
  %one = llvm.mlir.constant(1 : i32) : i32
  %c7 = llvm.mlir.constant(7 : i32) : i32
  %byte = llvm.mlir.constant(42 : i8) : i8
  %len = llvm.mlir.constant(4 : i32) : i32
  %slot = llvm.alloca %one x i32 : (i32) -> !llvm.ptr
  llvm.store %c7, %slot : i32, !llvm.ptr
  %gep = llvm.getelementptr %slot[0] : (!llvm.ptr) -> !llvm.ptr, i32
  "llvm.intr.memset"(%gep, %byte, %len) <{isVolatile = false}> : (!llvm.ptr, i8, i32) -> ()
  %r = llvm.load %slot : !llvm.ptr -> i32
  llvm.return %r : i32
}

// -----

// So does a memset.inline through a bitcast, of a float slot.
// CHECK-LABEL: llvm.func @memset_inline_through_bitcast
// CHECK-NOT: llvm.alloca
// CHECK-NOT: "llvm.intr.memset.inline"
// CHECK: %[[I:.*]] = llvm.mlir.constant(707406378 : i32) : i32
// CHECK: %[[F:.*]] = llvm.bitcast %[[I]] : i32 to f32
// CHECK: llvm.return %[[F]] : f32
llvm.func @memset_inline_through_bitcast() -> f32 {
  %one = llvm.mlir.constant(1 : i32) : i32
  %c7 = llvm.mlir.constant(7.0 : f32) : f32
  %byte = llvm.mlir.constant(42 : i8) : i8
  %slot = llvm.alloca %one x f32 : (i32) -> !llvm.ptr
  llvm.store %c7, %slot : f32, !llvm.ptr
  %cast = llvm.bitcast %slot : !llvm.ptr to !llvm.ptr
  "llvm.intr.memset.inline"(%cast, %byte) <{isVolatile = false, len = 4 : i32}> : (!llvm.ptr, i8) -> ()
  %r = llvm.load %slot : !llvm.ptr -> f32
  llvm.return %r : f32
}

// -----

// A memcpy into the slot through llvm.intr.launder.invariant.group defines it.
// CHECK-LABEL: llvm.func @memcpy_through_launder
// CHECK-SAME: (%[[SRC:.*]]: !llvm.ptr)
// CHECK-NOT: llvm.alloca
// CHECK: %[[V:.*]] = llvm.load %[[SRC]] : !llvm.ptr -> i32
// CHECK: llvm.return %[[V]] : i32
llvm.func @memcpy_through_launder(%src: !llvm.ptr) -> i32 {
  %one = llvm.mlir.constant(1 : i32) : i32
  %c7 = llvm.mlir.constant(7 : i32) : i32
  %len = llvm.mlir.constant(4 : i32) : i32
  %slot = llvm.alloca %one x i32 : (i32) -> !llvm.ptr
  llvm.store %c7, %slot : i32, !llvm.ptr
  %l = llvm.intr.launder.invariant.group %slot : !llvm.ptr
  "llvm.intr.memcpy"(%l, %src, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i32) -> ()
  %r = llvm.load %slot : !llvm.ptr -> i32
  llvm.return %r : i32
}

// -----

// And a memcpy out of the slot through llvm.intr.strip.invariant.group reads
// it.
// CHECK-LABEL: llvm.func @memcpy_from_strip
// CHECK-SAME: (%[[DST:.*]]: !llvm.ptr)
// CHECK-NOT: llvm.alloca
// CHECK: %[[C7:.*]] = llvm.mlir.constant(7 : i32) : i32
// CHECK: llvm.store %[[C7]], %[[DST]] : i32, !llvm.ptr
llvm.func @memcpy_from_strip(%dst: !llvm.ptr) {
  %one = llvm.mlir.constant(1 : i32) : i32
  %c7 = llvm.mlir.constant(7 : i32) : i32
  %len = llvm.mlir.constant(4 : i32) : i32
  %slot = llvm.alloca %one x i32 : (i32) -> !llvm.ptr
  llvm.store %c7, %slot : i32, !llvm.ptr
  %s = llvm.intr.strip.invariant.group %slot : !llvm.ptr
  "llvm.intr.memcpy"(%dst, %s, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i32) -> ()
  llvm.return
}

// -----

// A memcpy into a zero-index GEP of the slot in one arm of a branch is a
// definition there: the load after the join takes a block argument.
// CHECK-LABEL: llvm.func @chained_memcpy_in_branch
// CHECK-SAME: (%[[COND:.*]]: i1, %[[SRC:.*]]: !llvm.ptr)
// CHECK: %[[C7:.*]] = llvm.mlir.constant(7 : i32) : i32
// CHECK: llvm.cond_br %[[COND]], ^[[THEN:.*]], ^[[JOIN:.*]](%[[C7]] : i32)
// CHECK: ^[[THEN]]:
// CHECK: %[[V:.*]] = llvm.load %[[SRC]] : !llvm.ptr -> i32
// CHECK: llvm.br ^[[JOIN]](%[[V]] : i32)
// CHECK: ^[[JOIN]](%[[R:.*]]: i32):
// CHECK: llvm.return %[[R]] : i32
llvm.func @chained_memcpy_in_branch(%cond: i1, %src: !llvm.ptr) -> i32 {
  %one = llvm.mlir.constant(1 : i32) : i32
  %c7 = llvm.mlir.constant(7 : i32) : i32
  %len = llvm.mlir.constant(4 : i32) : i32
  %slot = llvm.alloca %one x i32 : (i32) -> !llvm.ptr
  llvm.store %c7, %slot : i32, !llvm.ptr
  llvm.cond_br %cond, ^bb1, ^bb2
^bb1:
  %gep = llvm.getelementptr %slot[0] : (!llvm.ptr) -> !llvm.ptr, i32
  "llvm.intr.memcpy"(%gep, %src, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i32) -> ()
  llvm.br ^bb2
^bb2:
  %r = llvm.load %slot : !llvm.ptr -> i32
  llvm.return %r : i32
}

// -----

// A memcpy out of a zero-index GEP of the slot after a join reads the slot
// there, so the join takes a block argument.
// CHECK-LABEL: llvm.func @chained_memcpy_read_after_join
// CHECK-SAME: (%[[COND:.*]]: i1, %[[DST:.*]]: !llvm.ptr)
// CHECK-DAG: %[[C7:.*]] = llvm.mlir.constant(7 : i32) : i32
// CHECK-DAG: %[[C9:.*]] = llvm.mlir.constant(9 : i32) : i32
// CHECK: llvm.cond_br %[[COND]], ^[[THEN:.*]], ^[[JOIN:.*]](%[[C7]] : i32)
// CHECK: ^[[THEN]]:
// CHECK: llvm.br ^[[JOIN]](%[[C9]] : i32)
// CHECK: ^[[JOIN]](%[[R:.*]]: i32):
// CHECK: llvm.store %[[R]], %[[DST]] : i32, !llvm.ptr
llvm.func @chained_memcpy_read_after_join(%cond: i1, %dst: !llvm.ptr) {
  %one = llvm.mlir.constant(1 : i32) : i32
  %c7 = llvm.mlir.constant(7 : i32) : i32
  %c9 = llvm.mlir.constant(9 : i32) : i32
  %len = llvm.mlir.constant(4 : i32) : i32
  %slot = llvm.alloca %one x i32 : (i32) -> !llvm.ptr
  llvm.store %c7, %slot : i32, !llvm.ptr
  llvm.cond_br %cond, ^bb1, ^bb2
^bb1:
  llvm.store %c9, %slot : i32, !llvm.ptr
  llvm.br ^bb2
^bb2:
  %gep = llvm.getelementptr %slot[0] : (!llvm.ptr) -> !llvm.ptr, i32
  "llvm.intr.memcpy"(%dst, %gep, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i32) -> ()
  llvm.return
}

// -----

// A memmove from the slot into a zero-index GEP of itself changes nothing;
// the slot stays in memory, as for a memmove from the slot onto itself.
// CHECK-LABEL: llvm.func @memmove_onto_itself_through_gep
// CHECK: %[[SLOT:.*]] = llvm.alloca
// CHECK: %[[GEP:.*]] = llvm.getelementptr %[[SLOT]][0]
// CHECK: "llvm.intr.memmove"(%[[GEP]], %[[SLOT]]
// CHECK: llvm.load %[[SLOT]]
llvm.func @memmove_onto_itself_through_gep() -> i32 {
  %one = llvm.mlir.constant(1 : i32) : i32
  %c7 = llvm.mlir.constant(7 : i32) : i32
  %len = llvm.mlir.constant(4 : i32) : i32
  %slot = llvm.alloca %one x i32 : (i32) -> !llvm.ptr
  llvm.store %c7, %slot : i32, !llvm.ptr
  %gep = llvm.getelementptr %slot[0] : (!llvm.ptr) -> !llvm.ptr, i32
  "llvm.intr.memmove"(%gep, %slot, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i32) -> ()
  %r = llvm.load %slot : !llvm.ptr -> i32
  llvm.return %r : i32
}

// -----

// The same through two different no-op pointer operations.
// CHECK-LABEL: llvm.func @memcpy_onto_itself_through_two_casts
// CHECK: llvm.alloca
// CHECK: "llvm.intr.memcpy"
llvm.func @memcpy_onto_itself_through_two_casts() -> i32 {
  %one = llvm.mlir.constant(1 : i32) : i32
  %c7 = llvm.mlir.constant(7 : i32) : i32
  %len = llvm.mlir.constant(4 : i32) : i32
  %slot = llvm.alloca %one x i32 : (i32) -> !llvm.ptr
  llvm.store %c7, %slot : i32, !llvm.ptr
  %gep = llvm.getelementptr %slot[0] : (!llvm.ptr) -> !llvm.ptr, i32
  %cast = llvm.bitcast %slot : !llvm.ptr to !llvm.ptr
  "llvm.intr.memcpy"(%gep, %cast, %len) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i32) -> ()
  %r = llvm.load %slot : !llvm.ptr -> i32
  llvm.return %r : i32
}
