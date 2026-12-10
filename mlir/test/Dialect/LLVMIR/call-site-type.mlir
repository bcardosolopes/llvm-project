// RUN: mlir-opt %s -split-input-file -verify-diagnostics | FileCheck %s

// A direct call whose call site has another function type than its
// callee, as LLVM IR allows, carries that type as a non-variadic
// var_callee_type. ClangIR's lowering makes such calls for
// __builtin_call_with_static_chain, which adds a `nest` argument, and for
// calls whose pointer arguments are in another address space than the
// callee's parameters.

llvm.func @f1(i32) -> i32

// CHECK-LABEL: llvm.func @extra_argument(
// CHECK:         llvm.call @f1(%{{.*}}, %{{.*}}) vararg(!llvm.func<i32 (ptr, i32)>) : (!llvm.ptr, i32) -> i32
llvm.func @extra_argument(%chain: !llvm.ptr, %arg: i32) -> i32 {
  %0 = llvm.call @f1(%chain, %arg) vararg(!llvm.func<i32 (ptr, i32)>) : (!llvm.ptr, i32) -> i32
  llvm.return %0 : i32
}

// -----

llvm.func @g(!llvm.ptr)

// CHECK-LABEL: llvm.func @other_address_space(
// CHECK:         llvm.call @g(%{{.*}}) vararg(!llvm.func<void (ptr<1>)>) : (!llvm.ptr<1>) -> ()
llvm.func @other_address_space(%p: !llvm.ptr<1>) {
  llvm.call @g(%p) vararg(!llvm.func<void (ptr<1>)>) : (!llvm.ptr<1>) -> ()
  llvm.return
}

// -----

llvm.func @f1(i32) -> i32

llvm.func @wrong_count(%chain: !llvm.ptr, %arg: i32) -> i32 {
  // expected-error@below {{expected var_callee_type to have 2 parameters}}
  %0 = llvm.call @f1(%chain, %arg) vararg(!llvm.func<i32 (ptr)>) : (!llvm.ptr, i32) -> i32
  llvm.return %0 : i32
}

// -----

llvm.func @f1(i32) -> i32

llvm.func @indirect(%fn: !llvm.ptr, %chain: !llvm.ptr, %arg: i32) -> i32 {
  // expected-error@below {{expected var_callee_type to be a variadic function type}}
  %0 = llvm.call %fn(%chain, %arg) vararg(!llvm.func<i32 (ptr, i32)>) : !llvm.ptr, (!llvm.ptr, i32) -> i32
  llvm.return %0 : i32
}

// -----

llvm.func @f1(i32) -> i32

llvm.func @wrong_type(%chain: !llvm.ptr, %arg: i32) -> i32 {
  // expected-error@below {{var_callee_type parameter type mismatch: 'i64' != 'i32'}}
  %0 = llvm.call @f1(%chain, %arg) vararg(!llvm.func<i32 (ptr, i64)>) : (!llvm.ptr, i32) -> i32
  llvm.return %0 : i32
}
