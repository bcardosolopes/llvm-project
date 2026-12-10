; Switch case values wider than 64 bits keep all their bits, and a zero
; aggregate without elements (an empty landingpad filter) stays
; `zeroinitializer` rather than becoming `undef`.

; Both only with their options (without them the translation is upstream's,
; whose output for this module the verifier rejects).

; RUN: mlir-translate -import-llvm -mlir-import-empty-zero-aggregate %s \
; RUN:   | mlir-translate -mlir-to-llvmir -mlir-export-wide-switch-cases \
; RUN:   | FileCheck %s
; The pass import takes the empty zero aggregate as zero too.
; RUN: mlir-translate -import-llvm -pass-import %s \
; RUN:   | mlir-translate -mlir-to-llvmir -mlir-export-wide-switch-cases \
; RUN:   | FileCheck %s

declare i32 @__gxx_personality_v0(...)
declare void @f()

; CHECK-LABEL: define i32 @wide_cases(
; CHECK: switch i128 %0, label %{{.*}} [
; CHECK-NEXT: i128 18446744073709551616, label
; CHECK-NEXT: i128 -1, label
; CHECK-NEXT: ]
define i32 @wide_cases(i128 %x) {
entry:
  switch i128 %x, label %d [
    i128 18446744073709551616, label %a
    i128 -1, label %b
  ]
a:
  ret i32 1
b:
  ret i32 2
d:
  ret i32 0
}

; CHECK-LABEL: define void @empty_filter(
; CHECK: landingpad { ptr, i32 }
; CHECK-NEXT: filter [0 x ptr] zeroinitializer
define void @empty_filter() personality ptr @__gxx_personality_v0 {
entry:
  invoke void @f() to label %ok unwind label %lp
ok:
  ret void
lp:
  %l = landingpad { ptr, i32 } filter [0 x ptr] zeroinitializer
  resume { ptr, i32 } %l
}
