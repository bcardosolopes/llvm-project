; LLVM lets each phi of a block order its incoming blocks. The block's first
; phi gives the block's order (`llvm.phi_positions`); a later phi with
; another order gets its own positions (`llvm.phi_arg_positions`) and keeps
; it through the round trip.

; RUN: mlir-translate -import-llvm -pass-import %s | FileCheck --check-prefix=IMPORT %s
; RUN: mlir-translate -import-llvm -pass-import %s | mlir-translate -mlir-to-llvmir -moved-pass-translation \
; RUN:   | FileCheck %s

; Fixed point: pass 1 and pass 2 must be byte-identical.
; RUN: mlir-translate -import-llvm -pass-import %s | mlir-translate -mlir-to-llvmir -moved-pass-translation > %t.pass1.ll
; RUN: mlir-translate -import-llvm -pass-import %t.pass1.ll | mlir-translate -mlir-to-llvmir -moved-pass-translation > %t.pass2.ll
; RUN: diff %t.pass1.ll %t.pass2.ll

; IMPORT-LABEL: llvm.func @two_orders(
; IMPORT: llvm.br ^bb3({{.*}}) {llvm.phi_arg_positions = [array<i32: -1, 1, -1>], llvm.phi_positions = array<i32: 0>}
; IMPORT: llvm.br ^bb3({{.*}}) {llvm.phi_arg_positions = [array<i32: -1, 0, -1>], llvm.phi_positions = array<i32: 1>}
; CHECK-LABEL: define i32 @two_orders(
; CHECK: phi i32 [ 1, %[[A:[0-9]+]] ], [ 2, %[[B:[0-9]+]] ]
; CHECK-NEXT: phi i32 [ 4, %[[B]] ], [ 3, %[[A]] ]
; CHECK-NEXT: phi i32 [ 5, %[[A]] ], [ 6, %[[B]] ]
define i32 @two_orders(i1 %c) {
entry:
  br i1 %c, label %a, label %b
a:
  br label %join
b:
  br label %join
join:
  %p = phi i32 [ 1, %a ], [ 2, %b ]
  %q = phi i32 [ 4, %b ], [ 3, %a ]
  %r = phi i32 [ 5, %a ], [ 6, %b ]
  %s = add i32 %p, %q
  %t = add i32 %s, %r
  ret i32 %t
}
