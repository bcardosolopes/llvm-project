; An MLIR terminator may name a successor more than once; the export reaches
; the repeated successor through a forwarding block. The edge's position among
; the block's incoming edges (`llvm.phi_positions`) and among those of a phi
; with an order of its own (`llvm.phi_arg_positions`) go with it to the
; forwarding branch, so the phis keep their orders.

; RUN: mlir-translate -import-llvm -pass-import %s | mlir-translate -mlir-to-llvmir -moved-pass-translation \
; RUN:   | FileCheck %s

; CHECK-LABEL: define i32 @switch_edges(
; CHECK: switch i32 %0, label %[[J:[0-9]+]] [
; CHECK-NEXT: i32 1, label %[[F:[0-9]+]]
; CHECK: phi i32 [ 1, %[[O:[0-9]+]] ], [ 2, %[[S:[0-9]+]] ], [ %{{[0-9]+}}, %[[F]] ]
; CHECK-NEXT: phi i32 [ 3, %[[S]] ], [ %{{[0-9]+}}, %[[F]] ], [ 4, %[[O]] ]
define i32 @switch_edges(i32 %x, i1 %c) {
entry:
  br i1 %c, label %s, label %o
o:
  br label %j
s:
  switch i32 %x, label %j [
    i32 1, label %j
  ]
j:
  %p = phi i32 [ 1, %o ], [ 2, %s ], [ 2, %s ]
  %q = phi i32 [ 3, %s ], [ 3, %s ], [ 4, %o ]
  %r = add i32 %p, %q
  ret i32 %r
}
