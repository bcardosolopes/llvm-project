; RUN: opt -passes=pre-isel-intrinsic-lowering -S -o - %s | FileCheck %s

target datalayout = "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128"
target triple = "aarch64-unknown-linux-android"

; The absolute layout: the std::type_info address is the pointer below the
; address point.
; CHECK-LABEL: define ptr @absolute(
; CHECK-NEXT:    [[SLOT:%.*]] = getelementptr inbounds ptr, ptr %vtable, i64 -1
; CHECK-NEXT:    [[TI:%.*]] = load ptr, ptr [[SLOT]], align 8
; CHECK-NEXT:    ret ptr [[TI]]
define ptr @absolute(ptr %vtable) {
  %ti = call ptr @llvm.typeid.load(ptr %vtable, metadata !"_ZTS1A", i1 false)
  ret ptr %ti
}

; The relative layout: the slot holds the 32-bit offset of the RTTI proxy from
; the address point, and the proxy holds the std::type_info address.
; CHECK-LABEL: define ptr @relative(
; CHECK-NEXT:    [[OFFSET_PTR:%.*]] = getelementptr i8, ptr %vtable, i32 -4
; CHECK-NEXT:    [[OFFSET:%.*]] = load i32, ptr [[OFFSET_PTR]], align 4
; CHECK-NEXT:    [[PROXY:%.*]] = getelementptr i8, ptr %vtable, i32 [[OFFSET]]
; CHECK-NEXT:    [[TI:%.*]] = load ptr, ptr [[PROXY]], align 8
; CHECK-NEXT:    ret ptr [[TI]]
define ptr @relative(ptr %vtable) {
  %ti = call ptr @llvm.typeid.load(ptr %vtable, metadata !"_ZTS1A", i1 true)
  ret ptr %ti
}

; CHECK-NOT: call ptr @llvm.typeid.load
declare ptr @llvm.typeid.load(ptr, metadata, i1 immarg)
