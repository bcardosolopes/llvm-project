// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// An operation with `llvm.no_fold` is built without folding, and it keeps
// the metadata its dialect attributes and annotations export to, as on the
// folding path: an explicitly unknown profile, and `!annotation`.

// CHECK: define <4 x i64> @blend()
// CHECK-SAME: !prof ![[ENTRY:[0-9]+]]
llvm.func @blend() -> vector<4xi64> attributes {function_entry_count = 10 : i64} {
  %mask = llvm.mlir.constant(dense<[true, true, false, false]> : vector<4xi1>) : vector<4xi1>
  %v = llvm.mlir.constant(dense<[100, 100, 7, 7]> : vector<4xi64>) : vector<4xi64>
  %zero = llvm.mlir.zero : vector<4xi64>
  // CHECK: %[[S:.*]] = select <4 x i1> <i1 true, i1 true, i1 false, i1 false>, <4 x i64> <i64 100, i64 100, i64 7, i64 7>, <4 x i64> zeroinitializer, !prof ![[UNKNOWN:[0-9]+]]
  %s = llvm.select %mask, %v, %zero {llvm.no_fold, llvm.unknown_prof = "sroa"} : vector<4xi1>, vector<4xi64>
  // CHECK: ret <4 x i64> %[[S]]
  llvm.return %s : vector<4xi64>
}

llvm.mlir.global internal @buffer(dense<0> : tensor<8xi8>) : !llvm.array<8 x i8>

// CHECK: define void @annotated()
llvm.func @annotated() {
  %p = llvm.mlir.addressof @buffer : !llvm.ptr
  %c0 = llvm.mlir.constant(0 : i8) : i8
  %len = llvm.mlir.constant(8 : i64) : i64
  // CHECK: call void @llvm.memset.p0.i64(ptr @buffer, i8 0, i64 8, i1 false), !annotation ![[ANN:[0-9]+]]
  "llvm.intr.memset"(%p, %c0, %len) <{isVolatile = false}> {llvm.no_fold, annotations = ["auto-init"]} : (!llvm.ptr, i8, i64) -> ()
  llvm.return
}

// CHECK-DAG: ![[ENTRY]] = !{!"function_entry_count", i64 10}
// CHECK-DAG: ![[UNKNOWN]] = !{!"unknown", !"sroa"}
// CHECK-DAG: ![[ANN]] = !{!"auto-init"}
