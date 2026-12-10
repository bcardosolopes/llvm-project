// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// A direct call with a non-variadic var_callee_type, the call site's
// own function type, translates to a direct call of that type.

llvm.func @f1(i32) -> i32

// CHECK-LABEL: define i32 @extra_argument(
// CHECK:         call i32 @f1(ptr nest %{{.*}}, i32 %{{.*}})
llvm.func @extra_argument(%chain: !llvm.ptr, %arg: i32) -> i32 {
  %0 = llvm.call @f1(%chain, %arg) vararg(!llvm.func<i32 (ptr, i32)>) {arg_attrs = [{llvm.nest}, {}]} : (!llvm.ptr, i32) -> i32
  llvm.return %0 : i32
}
