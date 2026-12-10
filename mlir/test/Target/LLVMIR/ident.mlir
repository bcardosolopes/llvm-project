// RUN: mlir-translate -mlir-to-llvmir -split-input-file %s | FileCheck %s

// CHECK: !llvm.ident = !{![[ID:[0-9]+]]}
// CHECK: ![[ID]] = !{!"flang version 61.7.4"}
module attributes {llvm.ident = "flang version 61.7.4"} {
}

// -----

// Every entry of the list reaches the module, in order, each as its own node.

// CHECK: !llvm.ident = !{![[A:[0-9]+]], ![[B:[0-9]+]], ![[C:[0-9]+]]}
// CHECK-DAG: ![[A]] = !{!"clang version 1"}
// CHECK-DAG: ![[B]] = !{!"clang version 2"}
// CHECK-DAG: ![[C]] = !{!"flang version 3"}
module attributes {llvm.ident = ["clang version 1", "clang version 2", "flang version 3"]} {
}
