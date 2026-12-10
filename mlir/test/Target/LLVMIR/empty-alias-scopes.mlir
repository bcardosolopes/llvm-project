// RUN: mlir-translate -mlir-to-llvmir -mlir-llvm-export-empty-alias-scopes %s | FileCheck %s
// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s --check-prefix=DEFAULT

// Without the option, as upstream: an empty list is no metadata.
// DEFAULT-LABEL: define void @empty_lists
// DEFAULT: load i32, ptr %{{.*}}, align 4{{$}}

// An empty list of alias scopes is an empty node, as LLVM's MDNode::intersect
// leaves when it intersects disjoint lists; an absent list is no metadata.

// CHECK-LABEL: define void @empty_lists
llvm.func @empty_lists(%arg0: !llvm.ptr) {
  // CHECK: load i32, ptr %{{.*}}, align 4, !alias.scope ![[EMPTY:[0-9]+]], !noalias ![[EMPTY]]
  %0 = llvm.load %arg0 {alias_scopes = [], noalias_scopes = []} : !llvm.ptr -> i32
  // CHECK: store i32 %{{.*}}, ptr %{{.*}}, align 4{{$}}
  llvm.store %0, %arg0 : i32, !llvm.ptr
  llvm.return
}

// CHECK: ![[EMPTY]] = !{}
