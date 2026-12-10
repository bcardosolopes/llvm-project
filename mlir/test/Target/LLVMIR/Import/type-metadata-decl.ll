; RUN: mlir-translate -import-llvm -split-input-file %s | FileCheck %s

; Test that !type metadata on function DECLARATIONS is imported, with an
; integer type id (e.g. on an assembly function linked from a .s file).

; CHECK-LABEL: llvm.func @asm_func()
; CHECK-SAME: llvm.type_metadata = [{kind = "constant", offset = 0 : i64, typeId = 55584342017 : i64}]
declare !type !0 void @asm_func()

!0 = !{i64 0, i64 55584342017}

; // -----

; A declaration carrying a string typeId
; should also round-trip into MLIR.

; CHECK-LABEL: llvm.func @decl_with_string_type
; CHECK-SAME: llvm.type_metadata = [{offset = 0 : i64, typeId = "_ZTSFvvE"}]
declare !type !0 void @decl_with_string_type()

!0 = !{i64 0, !"_ZTSFvvE"}

; // -----

; Multiple !type entries (integer + symbolic) on the same declaration.

; CHECK-LABEL: llvm.func @decl_with_multiple_types
; CHECK-SAME: llvm.type_metadata = [{kind = "constant", offset = 0 : i64, typeId = 55584342017 : i64}, {offset = 8 : i64, typeId = "_ZTSFvvE"}]
declare !type !0 !type !1 void @decl_with_multiple_types()

!0 = !{i64 0, i64 55584342017}
!1 = !{i64 8, !"_ZTSFvvE"}
