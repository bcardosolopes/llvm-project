; RUN: mlir-translate -import-llvm %s | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck --check-prefix=ROUND %s
; RUN: not mlir-translate -import-llvm %S/Inputs/operand-bundle-metadata.ll \
; RUN:   2>&1 | FileCheck --check-prefix=METADATA %s

; Calls and invokes keep their operand bundles, in order and with empty
; bundles, and the export writes them back.

declare void @callee()
declare i32 @__gxx_personality_v0(...)

; CHECK-LABEL: llvm.func @direct(
; CHECK: llvm.call @callee() ["deopt"(%{{.*}}, %{{.*}} : i32, i64)] : () -> ()
; ROUND-LABEL: define void @direct(
; ROUND: call void @callee() [ "deopt"(i32 1, i64 2) ]
define void @direct() {
  call void @callee() [ "deopt"(i32 1, i64 2) ]
  ret void
}

; CHECK-LABEL: llvm.func @indirect(
; CHECK: llvm.call %{{.*}}() ["kcfi"(%{{.*}} : i32), "empty"()] : !llvm.ptr, () -> ()
; ROUND-LABEL: define void @indirect(
; ROUND: call void %0() [ "kcfi"(i32 42), "empty"() ]
define void @indirect(ptr %fp) {
  call void %fp() [ "kcfi"(i32 42), "empty"() ]
  ret void
}

; CHECK-LABEL: llvm.func @inv(
; CHECK: llvm.invoke @callee() to ^{{.*}} unwind ^{{.*}} ["deopt"(%{{.*}} : i32)] : () -> ()
; ROUND-LABEL: define void @inv(
; ROUND: invoke void @callee() [ "deopt"(i32 3) ]
define void @inv() personality ptr @__gxx_personality_v0 {
  invoke void @callee() [ "deopt"(i32 3) ] to label %ok unwind label %lp
ok:
  ret void
lp:
  %l = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %l
}

; METADATA: error: unhandled operand bundle "md": a metadata input has no dialect representation: call void @callee() [ "md"(metadata !"x") ]
