; RUN: mlir-translate -import-llvm %s | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck --check-prefix=EXPORT %s

; llvm.typeid.load, the RTTI read of a polymorphic typeid, keeps its type name
; and its layout through import and export.

; CHECK-LABEL: llvm.func @reads
; CHECK: llvm.intr.typeid.load %{{.*}} {type_name = "_ZTS1A"} : !llvm.ptr
; CHECK: llvm.intr.typeid.load %{{.*}} {relative, type_name = "_ZTSN12_GLOBAL__N_11BE"} : !llvm.ptr

; EXPORT-LABEL: define ptr @reads(ptr
; EXPORT: call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1A", i1 false)
; EXPORT: call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTSN12_GLOBAL__N_11BE", i1 true)

define ptr @reads(ptr %vtable) {
  %a = call ptr @llvm.typeid.load(ptr %vtable, metadata !"_ZTS1A", i1 false)
  %b = call ptr @llvm.typeid.load(ptr %a, metadata !"_ZTSN12_GLOBAL__N_11BE", i1 true)
  ret ptr %b
}

declare ptr @llvm.typeid.load(ptr, metadata, i1 immarg)
