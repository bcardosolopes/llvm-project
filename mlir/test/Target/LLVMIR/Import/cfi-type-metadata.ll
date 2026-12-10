; RUN: mlir-translate -import-llvm -split-input-file %s | FileCheck %s

; Test that !type metadata on functions is imported as llvm.type_metadata
; ArrayAttr with DictionaryAttr entries containing "offset" and "typeId".

; CHECK-LABEL: llvm.func @func_with_type_metadata
; CHECK-SAME: llvm.type_metadata = [{offset = 0 : i64, typeId = "_ZTS1A"}, {offset = 0 : i64, typeId = "_ZTS1B"}]
define void @func_with_type_metadata() !type !0 !type !1 {
  ret void
}

!0 = !{i64 0, !"_ZTS1A"}
!1 = !{i64 0, !"_ZTS1B"}

; // -----

; Test that !type metadata with non-zero offsets is handled correctly.

; CHECK-LABEL: llvm.func @func_with_offset_type
; CHECK-SAME: llvm.type_metadata = [{offset = 8 : i64, typeId = "_ZTS1C"}]
define void @func_with_offset_type() !type !0 {
  ret void
}

!0 = !{i64 8, !"_ZTS1C"}

; // -----

; Test that !type metadata on globals is imported correctly.

; CHECK: llvm.mlir.global external @vtable
; CHECK-SAME: llvm.type_metadata = [{offset = 0 : i64, typeId = "_ZTS1D"}, {offset = 16 : i64, typeId = "_ZTS1E"}]
@vtable = global [3 x ptr] zeroinitializer, !type !0, !type !1

!0 = !{i64 0, !"_ZTS1D"}
!1 = !{i64 16, !"_ZTS1E"}

; // -----

; The offset keeps its integer type: GlobalSplit writes i32 offsets.

; CHECK-LABEL: llvm.mlir.global private constant @vtable.0
; CHECK-SAME: llvm.type_metadata = [{offset = 16 : i32, typeId = "_ZTS1F"}]
@vtable.0 = private constant [3 x ptr] zeroinitializer, !type !0

!0 = !{i32 16, !"_ZTS1F"}
