; RUN: not llvm-as -disable-output %s 2>&1 | FileCheck %s

; CHECK: the type name operand of llvm.typeid.load must be a metadata string
define ptr @f(ptr %vtable) {
  %t = call ptr @llvm.typeid.load(ptr %vtable, metadata !0, i1 false)
  ret ptr %t
}

declare ptr @llvm.typeid.load(ptr, metadata, i1 immarg)

!0 = !{}
