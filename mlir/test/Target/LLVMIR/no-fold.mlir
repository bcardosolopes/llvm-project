// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// An operation whose operands are all constants folds into a constant on
// export, unless it carries `llvm.no_fold`: then it is an instruction, as a
// pass that replaced an instruction's operand with a constant leaves it.

// CHECK-LABEL: define i64 @kept
llvm.func @kept() -> i64 {
  %0 = llvm.mlir.undef : i64
  %1 = llvm.mlir.constant(4294967295 : i64) : i64
  // CHECK-NEXT: %[[AND:.*]] = and i64 undef, 4294967295
  %2 = llvm.and %0, %1 {llvm.no_fold} : i64
  %3 = llvm.mlir.constant(32 : i64) : i64
  // CHECK-NEXT: %[[SHL:.*]] = shl i64 %[[AND]], 32
  %4 = llvm.shl %2, %3 : i64
  // CHECK-NEXT: %[[TRUNC:.*]] = trunc i64 4294967296 to i32
  %5 = llvm.mlir.constant(4294967296 : i64) : i64
  %6 = llvm.trunc %5 {llvm.no_fold} : i64 to i32
  // CHECK-NEXT: %[[EXT:.*]] = zext i32 %[[TRUNC]] to i64
  %7 = llvm.zext %6 : i32 to i64
  // CHECK-NEXT: %[[OR:.*]] = or i64 %[[SHL]], %[[EXT]]
  %8 = llvm.or %4, %7 : i64
  // CHECK-NEXT: ret i64 %[[OR]]
  llvm.return %8 : i64
}

// CHECK-LABEL: define i64 @folded
llvm.func @folded() -> i64 {
  %0 = llvm.mlir.undef : i64
  %1 = llvm.mlir.constant(4294967295 : i64) : i64
  %2 = llvm.and %0, %1 : i64
  // CHECK-NEXT: ret i64 0
  llvm.return %2 : i64
}
