; RUN: mlir-translate -import-llvm %s | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck --check-prefix=EXPORT %s

; Type tests name their type identifier through a metadata operand: a string,
; an integer, or a distinct node. A distinct node must come back as the same
; node the !type entries name, or the test checks against a different type.

; CHECK-LABEL: llvm.func @internal_target
; CHECK-SAME: typeId = distinct{{\[}}[[$ID:[0-9]+]]{{\]}}<>
; CHECK-LABEL: llvm.func @tests
; CHECK: llvm.intr.type.test %{{.*}} {type_id = "_ZTSFvvE"} : !llvm.ptr
; CHECK: llvm.intr.public.type.test %{{.*}} {type_id = "_ZTS4Base"} : !llvm.ptr
; CHECK: llvm.intr.type.test %{{.*}} {constant_type_id, type_id = 1234 : i64} : !llvm.ptr
; CHECK: llvm.intr.type.test %{{.*}} {type_id = distinct{{\[}}[[$ID]]{{\]}}<>} : !llvm.ptr
; CHECK: llvm.intr.type.checked.load %{{.*}}, %{{.*}} {type_id = "_ZTS4Base"} : !llvm.ptr -> !llvm.struct<(ptr, i1)>
; CHECK: llvm.intr.type.checked.load.relative %{{.*}}, %{{.*}} {type_id = "_ZTS4Base"} : !llvm.ptr -> !llvm.struct<(ptr, i1)>

; EXPORT-LABEL: define void @internal_target() !type
; EXPORT-SAME: ![[TYPE:[0-9]+]]
; EXPORT: define void @tests(ptr
; EXPORT: call i1 @llvm.type.test(ptr %{{.*}}, metadata !"_ZTSFvvE")
; EXPORT: call i1 @llvm.public.type.test(ptr %{{.*}}, metadata !"_ZTS4Base")
; EXPORT: call i1 @llvm.type.test(ptr %{{.*}}, metadata i64 1234)
; EXPORT: call i1 @llvm.type.test(ptr %{{.*}}, metadata ![[DISTINCT:[0-9]+]])
; EXPORT: call { ptr, i1 } @llvm.type.checked.load(ptr %{{.*}}, i32 8, metadata !"_ZTS4Base")
; EXPORT: call { ptr, i1 } @llvm.type.checked.load.relative(ptr %{{.*}}, i32 4, metadata !"_ZTS4Base")
; EXPORT: ![[TYPE]] = !{i64 0, ![[DISTINCT]]}
; EXPORT: ![[DISTINCT]] = distinct !{}

define void @internal_target() !type !0 {
  ret void
}

define void @tests(ptr %p) {
  %a = call i1 @llvm.type.test(ptr %p, metadata !"_ZTSFvvE")
  %b = call i1 @llvm.public.type.test(ptr %p, metadata !"_ZTS4Base")
  %c = call i1 @llvm.type.test(ptr %p, metadata i64 1234)
  %d = call i1 @llvm.type.test(ptr %p, metadata !1)
  %e = call { ptr, i1 } @llvm.type.checked.load(ptr %p, i32 8, metadata !"_ZTS4Base")
  %f = call { ptr, i1 } @llvm.type.checked.load.relative(ptr %p, i32 4, metadata !"_ZTS4Base")
  ret void
}

declare i1 @llvm.type.test(ptr, metadata)
declare i1 @llvm.public.type.test(ptr, metadata)
declare { ptr, i1 } @llvm.type.checked.load(ptr, i32, metadata)
declare { ptr, i1 } @llvm.type.checked.load.relative(ptr, i32, metadata)

!0 = !{i64 0, !1}
!1 = distinct !{}
