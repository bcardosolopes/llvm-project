; A switch with repeated case destinations has one phi incoming value per
; edge. The export gives each repeated edge a forwarding block of its own
; (`ensureDistinctSuccessors`), whose edge takes the repeated edge's place
; among the incoming values. The forwarding blocks make the output differ from
; the input, so there is no fixed-point check here.

; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck %s

; CHECK-LABEL: define i32 @switch_repeated_destination(
; CHECK: phi i32 [ 5, %[[PRE:[0-9]+]] ], [ 7, %{{[0-9]+}} ], [ %{{[0-9]+}}, %{{[0-9]+}} ], [ 8, %{{[0-9]+}} ], [ %{{[0-9]+}}, %{{[0-9]+}} ]
; CHECK: phi i32 [ 5, %[[PRE]] ]
; CHECK: phi i32 [ 5, %[[PRE]] ]
define i32 @switch_repeated_destination(i32 %v, i1 %c) {
entry:
  br i1 %c, label %pre, label %other
pre:
  switch i32 %v, label %d [ i32 0, label %join
                            i32 1, label %x
                            i32 2, label %join
                            i32 3, label %join ]
x:
  br label %join
other:
  br label %join
d:
  ret i32 0
join:
  %p = phi i32 [ 5, %pre ], [ 7, %x ], [ 5, %pre ], [ 8, %other ], [ 5, %pre ]
  ret i32 %p
}
