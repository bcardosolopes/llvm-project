// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s | FileCheck %s
// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s --check-prefix=DEFAULT

// `llvm.const_use_times_by_value` gives a constant expression's uses
// their times and their order: the function's value count, then a value
// that is the constant, the count of its times and the times, the count of
// its places and the places. The translation hands them to LLVM with the
// globals' (`mlir.use_list_times`, `mlir.use_list_orders`), which
// `llvm::applyFunctionUseListOrders` applies. The constant is two values
// here, whose own orders cannot give its order: the places stand for them.
// Only the moved passes write the times: another translation ignores them.

// DEFAULT-NOT: mlir.use_list_times

// CHECK-LABEL: define void @f()
// CHECK-SAME: !mlir.use_list_times ![[TIMES:[0-9]+]]
// CHECK-SAME: !mlir.use_list_orders ![[ORDERS:[0-9]+]]
// CHECK: ![[TIMES]] = !{ptr getelementptr inbounds nuw (i8, ptr @s, i64 1), [2 x i32] [i32 2, i32 1]}
// CHECK: ![[ORDERS]] = !{ptr getelementptr inbounds nuw (i8, ptr @s, i64 1), [2 x i32] [i32 1, i32 0]}

llvm.mlir.global external @s() : !llvm.array<8 x i8>
llvm.func @use(!llvm.ptr)

llvm.func @f() attributes {
    llvm.const_use_times_by_value = array<i32: 5, 3, 2, 2, 1, 2, 1, 0>} {
  %0 = llvm.mlir.constant(1 : i64) : i64
  %1 = llvm.mlir.addressof @s : !llvm.ptr
  %2 = llvm.getelementptr inbounds|nuw %1[%0] : (!llvm.ptr, i64) -> !llvm.ptr, i8
  %3 = llvm.getelementptr inbounds|nuw %1[%0] : (!llvm.ptr, i64) -> !llvm.ptr, i8
  llvm.call @use(%2) : (!llvm.ptr) -> ()
  llvm.call @use(%3) : (!llvm.ptr) -> ()
  llvm.return
}
