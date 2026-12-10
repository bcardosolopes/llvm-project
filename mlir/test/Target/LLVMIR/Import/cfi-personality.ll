; RUN: mlir-translate -import-llvm -split-input-file %s | FileCheck %s

; Test that personality functions wrapped in no_cfi are correctly imported.

declare i32 @__gxx_personality_v0(...)

; CHECK-LABEL: llvm.func @nocfi_personality
; CHECK-SAME: personality = @__gxx_personality_v0
define void @nocfi_personality() personality ptr no_cfi @__gxx_personality_v0 {
entry:
  invoke void @may_throw() to label %cont unwind label %lpad
cont:
  ret void
lpad:
  %0 = landingpad { ptr, i32 } catch ptr null
  ret void
}

declare void @may_throw()

; // -----

; Test that personality functions referenced through an alias (CFI jump table
; alias pattern) are correctly imported. The alias maps to the same GEP
; expression that CFI uses as the personality.

@.cfi.jumptable = global [100 x [4 x i8]] zeroinitializer

@__gxx_personality_v0.cfi_jt = alias i8, getelementptr inbounds ([100 x [4 x i8]], ptr @.cfi.jumptable, i64 0, i64 42)

; CHECK-LABEL: llvm.func @gep_personality
; CHECK-SAME: personality = @__gxx_personality_v0.cfi_jt
define void @gep_personality() personality ptr getelementptr inbounds ([100 x [4 x i8]], ptr @.cfi.jumptable, i64 0, i64 42) {
entry:
  invoke void @may_throw2() to label %cont unwind label %lpad
cont:
  ret void
lpad:
  %0 = landingpad { ptr, i32 } catch ptr null
  ret void
}

declare void @may_throw2()

; // -----

; Test that a plain function personality (the common case) still works.

declare i32 @__gcc_personality_v0(...)

; CHECK-LABEL: llvm.func @plain_personality
; CHECK-SAME: personality = @__gcc_personality_v0
define void @plain_personality() personality ptr @__gcc_personality_v0 {
entry:
  invoke void @may_throw3() to label %cont unwind label %lpad
cont:
  ret void
lpad:
  %0 = landingpad { ptr, i32 } catch ptr null
  ret void
}

declare void @may_throw3()
