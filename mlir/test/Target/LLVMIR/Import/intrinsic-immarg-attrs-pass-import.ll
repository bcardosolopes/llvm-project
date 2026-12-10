; RUN: mlir-translate -import-llvm -pass-import %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck %s
; RUN: mlir-translate -import-llvm %s \
; RUN:   | mlir-translate -mlir-to-llvmir | FileCheck --check-prefix=DEFAULT %s

; The call-site attributes of an intrinsic's immediate argument, which the
; op holds as an attribute rather than an operand: LLVM 22 clang writes
; `noundef` on a memory intrinsic's `isvolatile`. The pass import keeps them;
; without it they are dropped, as before.

declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1 immarg)
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1 immarg)

; CHECK-LABEL: define void @f(
; CHECK: call void @llvm.memcpy.p0.p0.i64(ptr noundef align 1 %{{.*}}, ptr noundef align 1 %{{.*}}, i64 noundef %{{.*}}, i1 noundef false)
; CHECK: call void @llvm.memset.p0.i64(ptr noundef align 4 %{{.*}}, i8 noundef 0, i64 noundef %{{.*}}, i1 noundef false)
; DEFAULT-LABEL: define void @f(
; DEFAULT: call void @llvm.memcpy.p0.p0.i64(ptr noundef align 1 %{{.*}}, ptr noundef align 1 %{{.*}}, i64 noundef %{{.*}}, i1 false)
; DEFAULT: call void @llvm.memset.p0.i64(ptr noundef align 4 %{{.*}}, i8 noundef 0, i64 noundef %{{.*}}, i1 false)
define void @f(ptr %d, ptr %s, i64 %n) {
  call void @llvm.memcpy.p0.p0.i64(ptr noundef align 1 %d, ptr noundef align 1 %s, i64 noundef %n, i1 noundef false)
  call void @llvm.memset.p0.i64(ptr noundef align 4 %d, i8 noundef 0, i64 noundef %n, i1 noundef false)
  ret void
}
