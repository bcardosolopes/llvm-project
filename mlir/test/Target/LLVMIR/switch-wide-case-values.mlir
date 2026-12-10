// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// The export writes each switch case value with every bit of the switch's
// type. It used to write `APInt::getLimitedValue()`, which is UINT64_MAX for
// a value that does not fit in 64 unsigned bits, such as a negative value of
// a type wider than 64 bits.

// Two such cases became one value, which the verifier rejects.
// CHECK-LABEL: define i32 @two_wide_cases(
// CHECK: switch i112 %{{.*}}, label %{{[0-9]+}} [
// CHECK-NEXT: i112 -1, label %[[CASE:[0-9]+]]
// CHECK-NEXT: i112 -2, label %[[CASE]]
// CHECK-NEXT: ]
llvm.func @two_wide_cases(%arg0: i112) -> i32 {
  %0 = llvm.mlir.constant(0 : i32) : i32
  %1 = llvm.mlir.constant(1 : i32) : i32
  llvm.switch %arg0 : i112, ^bb1 [
    -1: ^bb2,
    -2: ^bb2
  ]
^bb1:
  llvm.return %0 : i32
^bb2:
  llvm.return %1 : i32
}

// One such case silently became 18446744073709551615.
// CHECK-LABEL: define i32 @one_wide_case(
// CHECK: switch i112 %{{.*}}, label %{{[0-9]+}} [
// CHECK-NEXT: i112 -1, label %{{[0-9]+}}
// CHECK-NEXT: ]
llvm.func @one_wide_case(%arg0: i112) -> i32 {
  %0 = llvm.mlir.constant(0 : i32) : i32
  %1 = llvm.mlir.constant(1 : i32) : i32
  llvm.switch %arg0 : i112, ^bb1 [
    -1: ^bb2
  ]
^bb1:
  llvm.return %0 : i32
^bb2:
  llvm.return %1 : i32
}

// A case value that fits in 64 bits is written as before.
// CHECK-LABEL: define i32 @narrow_case(
// CHECK: switch i112 %{{.*}}, label %{{[0-9]+}} [
// CHECK-NEXT: i112 7, label %{{[0-9]+}}
// CHECK-NEXT: ]
llvm.func @narrow_case(%arg0: i112) -> i32 {
  %0 = llvm.mlir.constant(0 : i32) : i32
  %1 = llvm.mlir.constant(1 : i32) : i32
  llvm.switch %arg0 : i112, ^bb1 [
    7: ^bb2
  ]
^bb1:
  llvm.return %0 : i32
^bb2:
  llvm.return %1 : i32
}
