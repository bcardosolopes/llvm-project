; llvm.typeid.load marks a typeid's read of the RTTI slot. The middle end may
; merge two such reads or inline the function holding one, but never turns one
; back into a plain load: only code generation lowers it.
; RUN: opt -passes=instcombine -S %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,TWO,CALL
; RUN: opt -passes=gvn -S %s | FileCheck %s --check-prefixes=CHECK,ONE,CALL
; RUN: opt -passes=early-cse -S %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ONE,CALL,DEAD
; RUN: opt -passes=inline -S %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,TWO,INLINE
; RUN: opt -passes='default<O2>' -S %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ONE,INLINE,DEAD

target datalayout = "e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128"
target triple = "aarch64-unknown-linux-android"

@_ZTV1A = constant { [3 x ptr] } { [3 x ptr] [ptr null, ptr @_ZTI1A, ptr null] }
@_ZTI1A = constant { ptr, ptr } { ptr null, ptr null }

; Two reads of one object's dynamic type with no write between them.
; CHECK-LABEL: define ptr @twice(
; CHECK:         call ptr @llvm.typeid.load(ptr {{.*}}, metadata !"_ZTS1A", i1 false)
; TWO:           call ptr @llvm.typeid.load(ptr {{.*}}, metadata !"_ZTS1A", i1 false)
; ONE-NOT:       call ptr @llvm.typeid.load
; CHECK-NOT:     getelementptr {{.*}}, i64 -1
; CHECK:         ret ptr
define ptr @twice(ptr %obj) {
  %v1 = load ptr, ptr %obj, align 8
  %t1 = call ptr @llvm.typeid.load(ptr %v1, metadata !"_ZTS1A", i1 false)
  %v2 = load ptr, ptr %obj, align 8
  %t2 = call ptr @llvm.typeid.load(ptr %v2, metadata !"_ZTS1A", i1 false)
  %n1 = getelementptr inbounds i8, ptr %t1, i64 8
  %name = load ptr, ptr %n1, align 8
  %same = icmp eq ptr %t1, %t2
  %r = select i1 %same, ptr %name, ptr null
  ret ptr %r
}

; A read through a known vtable stays a marked read.
; CHECK-LABEL: define ptr @known_vtable(
; CHECK:         call ptr @llvm.typeid.load(ptr {{.*}}@_ZTV1A, i64 16), metadata !"_ZTS1A", i1 false)
define ptr @known_vtable() {
  %t = call ptr @llvm.typeid.load(ptr getelementptr inbounds (i8, ptr @_ZTV1A, i64 16), metadata !"_ZTS1A", i1 false)
  ret ptr %t
}

; CHECK-LABEL: define ptr @dynamic_type(
; CHECK:         call ptr @llvm.typeid.load(ptr {{.*}}, metadata !"_ZTS1B", i1 true)
define ptr @dynamic_type(ptr %obj) {
  %v = load ptr, ptr %obj, align 8
  %t = call ptr @llvm.typeid.load(ptr %v, metadata !"_ZTS1B", i1 true)
  ret ptr %t
}

; The read survives inlining into a caller.
; CHECK-LABEL: define ptr @caller(
; CALL:          call ptr @dynamic_type(
; INLINE-NOT:    call ptr @dynamic_type(
; INLINE:        call ptr @llvm.typeid.load(ptr {{.*}}, metadata !"_ZTS1B", i1 true)
define ptr @caller(ptr %obj) {
  %t = call ptr @dynamic_type(ptr %obj)
  ret ptr %t
}

; An unused read is dead code.
; CHECK-LABEL: define void @unused(
; DEAD-NOT:      call ptr @llvm.typeid.load
; CHECK:         ret void
define void @unused(ptr %vtable) {
  %t = call ptr @llvm.typeid.load(ptr %vtable, metadata !"_ZTS1A", i1 false)
  ret void
}

declare ptr @llvm.typeid.load(ptr, metadata, i1 immarg)
