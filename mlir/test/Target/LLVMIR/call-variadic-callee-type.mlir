// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// A call of a variadic callee uses the type it gives explicitly, as a
// static-chain call's type declares its chain. A call without one, or with
// the callee's own type, gets the callee's type.

llvm.func @g(!llvm.ptr, ...) -> i32
llvm.func @__gxx_personality_v0(...) -> i32

// CHECK-LABEL: define i32 @own_type(
// CHECK: call i32 (ptr, ptr, ...) @g(ptr nest %0, ptr %1, i32 1)
llvm.func @own_type(%c: !llvm.ptr, %r: !llvm.ptr) -> i32 {
  %one = llvm.mlir.constant(1 : i32) : i32
  %0 = llvm.call @g(%c, %r, %one) vararg(!llvm.func<i32 (ptr, ptr, ...)>) : (!llvm.ptr {llvm.nest}, !llvm.ptr, i32) -> i32
  llvm.return %0 : i32
}

// CHECK-LABEL: define i32 @callee_type(
// CHECK: call i32 (ptr, ...) @g(ptr %0, ptr %1, i32 1)
llvm.func @callee_type(%c: !llvm.ptr, %r: !llvm.ptr) -> i32 {
  %one = llvm.mlir.constant(1 : i32) : i32
  %0 = llvm.call @g(%c, %r, %one) vararg(!llvm.func<i32 (ptr, ...)>) : (!llvm.ptr, !llvm.ptr, i32) -> i32
  llvm.return %0 : i32
}

// CHECK-LABEL: define i32 @invoke_own_type(
// CHECK: invoke i32 (ptr, ptr, ...) @g(ptr nest %0, ptr %1, i32 1)
llvm.func @invoke_own_type(%c: !llvm.ptr, %r: !llvm.ptr) -> i32 attributes {personality = @__gxx_personality_v0} {
  %one = llvm.mlir.constant(1 : i32) : i32
  %0 = llvm.invoke @g(%c, %r, %one) to ^bb1 unwind ^bb2 vararg(!llvm.func<i32 (ptr, ptr, ...)>) : (!llvm.ptr {llvm.nest}, !llvm.ptr, i32) -> i32
^bb1:
  llvm.return %0 : i32
^bb2:
  %1 = llvm.landingpad cleanup : !llvm.struct<(ptr, i32)>
  llvm.resume %1 : !llvm.struct<(ptr, i32)>
}
