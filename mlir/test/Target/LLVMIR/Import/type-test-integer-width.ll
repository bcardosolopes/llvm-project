; RUN: mlir-translate -import-llvm %s | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck --check-prefix=EXPORT %s

; An integer type identifier keeps its type: `i8 -1` and `i64 -1` are different
; type identifiers, in type tests and in !type entries.

; CHECK-LABEL: llvm.mlir.global external @g
; CHECK-SAME: typeId = -1 : i8
; CHECK-LABEL: llvm.mlir.global external @h
; CHECK-SAME: typeId = -1 : i64
; CHECK-LABEL: llvm.func @tests
; CHECK: llvm.intr.type.test %{{.*}} {constant_type_id, type_id = 7 : i32} : !llvm.ptr
; CHECK: llvm.intr.type.test %{{.*}} {constant_type_id, type_id = true} : !llvm.ptr
; CHECK: llvm.intr.type.test %{{.*}} {constant_type_id, type_id = -1 : i8} : !llvm.ptr
; CHECK: llvm.intr.type.test %{{.*}} {constant_type_id, type_id = -1 : i64} : !llvm.ptr
; CHECK: llvm.intr.type.test %{{.*}} {constant_type_id, type_id = 1 : i128} : !llvm.ptr

; EXPORT: @g = global i32 0, !type ![[G:[0-9]+]]
; EXPORT: @h = global i32 0, !type ![[H:[0-9]+]]
; EXPORT: call i1 @llvm.type.test(ptr %{{.*}}, metadata i32 7)
; EXPORT: call i1 @llvm.type.test(ptr %{{.*}}, metadata i1 true)
; EXPORT: call i1 @llvm.type.test(ptr %{{.*}}, metadata i8 -1)
; EXPORT: call i1 @llvm.type.test(ptr %{{.*}}, metadata i64 -1)
; EXPORT: call i1 @llvm.type.test(ptr %{{.*}}, metadata i128 1)
; EXPORT-DAG: ![[G]] = !{i64 0, i8 -1}
; EXPORT-DAG: ![[H]] = !{i64 0, i64 -1}

@g = global i32 0, !type !0
@h = global i32 0, !type !1

define void @tests(ptr %p) {
  %a = call i1 @llvm.type.test(ptr %p, metadata i32 7)
  %b = call i1 @llvm.type.test(ptr %p, metadata i1 true)
  %c = call i1 @llvm.type.test(ptr %p, metadata i8 -1)
  %d = call i1 @llvm.type.test(ptr %p, metadata i64 -1)
  %e = call i1 @llvm.type.test(ptr %p, metadata i128 1)
  ret void
}

declare i1 @llvm.type.test(ptr, metadata)

!0 = !{i64 0, i8 -1}
!1 = !{i64 0, i64 -1}
