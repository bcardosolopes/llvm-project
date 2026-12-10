// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s | FileCheck %s
// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck --check-prefix=DEFAULT %s

// With -moved-pass-translation, `llvm.loop.unroll.runtime.disable` is
// written in LLVM's own form: the node alone, no value. Without it, the
// export writes upstream's boolean node.

// CHECK-LABEL: @unrollRuntimeDisable
llvm.func @unrollRuntimeDisable() {
  // CHECK: br {{.*}} !llvm.loop ![[LOOP_NODE:[0-9]+]]
  llvm.br ^bb1 {loop_annotation = #llvm.loop_annotation<unroll = <runtimeDisable = true>>}
^bb1:
  llvm.return
}

// CHECK-DAG: ![[LOOP_NODE]] = distinct !{![[LOOP_NODE]], ![[RT:[0-9]+]]}
// CHECK-DAG: ![[RT]] = !{!"llvm.loop.unroll.runtime.disable"}
// DEFAULT: !{!"llvm.loop.unroll.runtime.disable", i1 true}
