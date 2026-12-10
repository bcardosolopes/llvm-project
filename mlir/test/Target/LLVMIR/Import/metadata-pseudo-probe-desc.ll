; RUN: split-file %s %t
; RUN: mlir-translate -import-llvm %t/present.ll | FileCheck %s
; RUN: mlir-translate -import-llvm %t/present.ll | mlir-translate -mlir-to-llvmir | FileCheck %s --check-prefix=ROUNDTRIP
; RUN: mlir-translate -import-llvm %t/empty.ll | FileCheck %s --check-prefix=EMPTY
; RUN: mlir-translate -import-llvm %t/empty.ll | mlir-translate -mlir-to-llvmir | FileCheck %s --check-prefix=EMPTY-RT
; RUN: mlir-translate -import-llvm %t/absent.ll | FileCheck %s --check-prefix=QUIET
; RUN: mlir-translate -import-llvm %t/absent.ll | mlir-translate -mlir-to-llvmir | FileCheck %s --check-prefix=QUIET

; CHECK: module attributes {
; CHECK-SAME: llvm.pseudo_probe_desc = {{\[\[}}96811449310638556, 158685863547, "_Z7computeii"], [-1, 42, "foo"]]

; ROUNDTRIP: !llvm.pseudo_probe_desc = !{![[D0:[0-9]+]], ![[D1:[0-9]+]]}
; ROUNDTRIP-DAG: ![[D0]] = !{i64 96811449310638556, i64 158685863547, !"_Z7computeii"}
; ROUNDTRIP-DAG: ![[D1]] = !{i64 -1, i64 42, !"foo"}

; EMPTY: module attributes {
; EMPTY-SAME: llvm.pseudo_probe_desc = []
; EMPTY-RT: !llvm.pseudo_probe_desc = !{}

; QUIET-NOT: pseudo_probe_desc

;--- present.ll
define void @foo() {
  ret void
}
!llvm.pseudo_probe_desc = !{!0, !1}
!0 = !{i64 96811449310638556, i64 158685863547, !"_Z7computeii"}
!1 = !{i64 -1, i64 42, !"foo"}

;--- empty.ll
@g = global i32 0
!llvm.pseudo_probe_desc = !{}

;--- absent.ll
define void @bar() {
  ret void
}
