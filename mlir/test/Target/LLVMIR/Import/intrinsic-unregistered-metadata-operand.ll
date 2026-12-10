; RUN: not mlir-translate -import-llvm %s 2>&1 | FileCheck %s

; A *real* intrinsic with a metadata operand that this tree does not model.
; `llvm.codeview.annotation` has no dialect op here, so it falls back to
; `convertUnregisteredIntrinsic`, which hands every operand to
; `convertIntrinsicArguments` -- and that asserted on metadata rather than
; declining:
;
;   Assertion `!isa<llvm::MetadataAsValue>(value) && "expected value to not be
;   metadata"' failed.
;
; When `llvm.codeview.annotation` gains an op, move this test to another
; unmodelled metadata-operand intrinsic rather than deleting it.

; The CHECK-NOT is what tells this test apart from the pre-change code in a
; release build: there `convertValue` declined with "unhandled value" instead
; of asserting, and "unhandled intrinsic" alone was printed either way.

; CHECK-NOT: unhandled value
; CHECK: error: unhandled intrinsic: {{.*}}llvm.codeview.annotation

declare void @llvm.codeview.annotation(metadata)

define void @annotates() {
  call void @llvm.codeview.annotation(metadata !{!"annotation"})
  ret void
}
