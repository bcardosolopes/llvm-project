// RUN: mlir-translate -mlir-to-llvmir -split-input-file %s | FileCheck %s

// Test that personality referencing an alias (CFI pattern) is exported correctly.
// The personality attr references the alias, and the export should look up the
// alias via llvmModule->getNamedValue() when lookupFunction() fails.

// CHECK: define void @alias_personality() personality ptr @__gxx_personality_v0.cfi_jt
llvm.mlir.global external @".cfi.jumptable"(dense<0> : tensor<100x4xi8>) {addr_space = 0 : i32} : !llvm.array<100 x array<4 x i8>>
llvm.mlir.alias external @__gxx_personality_v0.cfi_jt : i8 {
  %0 = llvm.mlir.addressof @".cfi.jumptable" : !llvm.ptr
  %1 = llvm.mlir.constant(0 : i64) : i64
  %2 = llvm.mlir.constant(42 : i64) : i64
  %3 = llvm.getelementptr inbounds %0[%1, %2] : (!llvm.ptr, i64, i64) -> !llvm.ptr, !llvm.array<100 x array<4 x i8>>
  llvm.return %3 : !llvm.ptr
}

llvm.func @may_throw() attributes {sym_visibility = "private"}

llvm.func @alias_personality() attributes {personality = @__gxx_personality_v0.cfi_jt} {
  %0 = llvm.mlir.zero : !llvm.ptr
  llvm.invoke @may_throw() to ^bb1 unwind ^bb2 : () -> ()
^bb1:
  llvm.return
^bb2:
  %1 = llvm.landingpad (catch %0 : !llvm.ptr) : !llvm.struct<(ptr, i32)>
  llvm.return
}

// -----

// Test that personality referencing a plain function is exported correctly.

// CHECK: define void @plain_personality() personality ptr @__gxx_personality_v0
llvm.func @__gxx_personality_v0(...) -> i32

llvm.func @may_throw2() attributes {sym_visibility = "private"}

llvm.func @plain_personality() attributes {personality = @__gxx_personality_v0} {
  %0 = llvm.mlir.zero : !llvm.ptr
  llvm.invoke @may_throw2() to ^bb1 unwind ^bb2 : () -> ()
^bb1:
  llvm.return
^bb2:
  %1 = llvm.landingpad (catch %0 : !llvm.ptr) : !llvm.struct<(ptr, i32)>
  llvm.return
}
