; Tests CopyProf store instrumentation.
;
; RUN: opt < %s -passes='function(copyprof-stores)' -S | FileCheck %s

target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v64:64:64-v128:128:128-a0:0:64-s0:64:64-f80:128:128-n8:16:32:64"
target triple = "x86_64-unknown-linux-gnu"

;; Tests that a simple i32 store is instrumented.
define void @test_store_i32(ptr %a) {
entry:
  store i32 42, ptr %a, align 4
  ret void
}
; CHECK-LABEL: define void @test_store_i32(ptr %a)
; CHECK:         call void @__copyprof_store_callback(ptr %a, i64 4)
; CHECK-NEXT:    store i32 42, ptr %a

;; Tests that an i64 store is instrumented with the correct size.
define void @test_store_i64(ptr %a) {
entry:
  store i64 100, ptr %a, align 8
  ret void
}
; CHECK-LABEL: define void @test_store_i64(ptr %a)
; CHECK:         call void @__copyprof_store_callback(ptr %a, i64 8)
; CHECK-NEXT:    store i64 100, ptr %a

;; Tests that multiple stores in the same function are all instrumented.
define void @test_multiple_stores(ptr %a, ptr %b) {
entry:
  store i32 1, ptr %a, align 4
  store i32 2, ptr %b, align 4
  ret void
}
; CHECK-LABEL: define void @test_multiple_stores(ptr %a, ptr %b)
; CHECK:         call void @__copyprof_store_callback(ptr %a, i64 4)
; CHECK-NEXT:    store i32 1, ptr %a
; CHECK:         call void @__copyprof_store_callback(ptr %b, i64 4)
; CHECK-NEXT:    store i32 2, ptr %b

;; Tests that a function with no stores is not modified.
define i32 @test_no_stores(ptr %a) {
entry:
  %val = load i32, ptr %a
  ret i32 %val
}
; CHECK-LABEL: define i32 @test_no_stores(ptr %a)
; CHECK-NOT:     call void @__copyprof_store_callback
; CHECK:         ret i32

;; Tests that stores to non-default address spaces are not instrumented.
define void @test_addrspace_store(ptr addrspace(1) %a) {
entry:
  store i32 42, ptr addrspace(1) %a, align 4
  ret void
}
; CHECK-LABEL: define void @test_addrspace_store(ptr addrspace(1) %a)
; CHECK-NOT:     call void @__copyprof_store_callback
; CHECK:         store i32 42, ptr addrspace(1) %a
; CHECK-NEXT:    ret void

;; Tests that scalable vector stores are skipped as they have no
;; compile-time-constant store size.
define void @test_store_scalable_vector(ptr %a) {
entry:
  store <vscale x 4 x i32> zeroinitializer, ptr %a, align 16
  ret void
}
; CHECK-LABEL: define void @test_store_scalable_vector(ptr %a)
; CHECK-NOT:     call void @__copyprof_store_callback
; CHECK:         store <vscale x 4 x i32> zeroinitializer, ptr %a
; CHECK-NEXT:    ret void

;; Tests that a vector store is instrumented with the correct aggregate size.
define void @test_store_vector(ptr %a) {
entry:
  store <4 x i32> zeroinitializer, ptr %a, align 16
  ret void
}
; CHECK-LABEL: define void @test_store_vector(ptr %a)
; CHECK:         call void @__copyprof_store_callback(ptr %a, i64 16)
; CHECK-NEXT:    store <4 x i32> zeroinitializer, ptr %a

;; Tests that an aggregate store is instrumented with the correct size.
define void @test_store_struct(ptr %a) {
entry:
  store <{ i32, i16, i8 }> zeroinitializer, ptr %a
  ret void
}
; CHECK-LABEL: define void @test_store_struct(ptr %a)
; CHECK:         call void @__copyprof_store_callback(ptr %a, i64 7)
; CHECK-NEXT:    store <{ i32, i16, i8 }> zeroinitializer, ptr %a

;; Tests that volatile stores are instrumented.
define void @test_store_volatile(ptr %a) {
entry:
  store volatile i32 42, ptr %a, align 4
  ret void
}
; CHECK-LABEL: define void @test_store_volatile(ptr %a)
; CHECK:         call void @__copyprof_store_callback(ptr %a, i64 4)
; CHECK-NEXT:    store volatile i32 42, ptr %a

;; Tests that atomic stores are instrumented.
define void @test_store_atomic(ptr %a) {
entry:
  store atomic i32 42, ptr %a monotonic, align 4
  ret void
}
; CHECK-LABEL: define void @test_store_atomic(ptr %a)
; CHECK:         call void @__copyprof_store_callback(ptr %a, i64 4)
; CHECK-NEXT:    store atomic i32 42, ptr %a monotonic


;; Tests that memcpy instruments the destination with the dynamic length.
define void @test_memcpy(ptr %dst, ptr %src, i64 %n) {
entry:
  call void @llvm.memcpy.p0.p0.i64(ptr %dst, ptr %src, i64 %n, i1 false)
  ret void
}
; CHECK-LABEL: define void @test_memcpy(ptr %dst, ptr %src, i64 %n)
; CHECK:         call void @__copyprof_store_callback(ptr %dst, i64 %n)
; CHECK-NEXT:    call void @llvm.memcpy.p0.p0.i64(ptr %dst, ptr %src, i64 %n, i1 false)

;; Tests that a constant-length memset is instrumented with that length.
define void @test_memset(ptr %dst) {
entry:
  call void @llvm.memset.p0.i64(ptr %dst, i8 0, i64 64, i1 false)
  ret void
}
; CHECK-LABEL: define void @test_memset(ptr %dst)
; CHECK:         call void @__copyprof_store_callback(ptr %dst, i64 64)
; CHECK-NEXT:    call void @llvm.memset.p0.i64(ptr %dst, i8 0, i64 64, i1 false)

;; Tests that a sub-word memmove length is widened to the pointer width.
define void @test_memmove_i32_len(ptr %dst, ptr %src, i32 %n) {
entry:
  call void @llvm.memmove.p0.p0.i32(ptr %dst, ptr %src, i32 %n, i1 false)
  ret void
}
; CHECK-LABEL: define void @test_memmove_i32_len(ptr %dst, ptr %src, i32 %n)
; CHECK:         %[[WIDE:.*]] = zext i32 %n to i64
; CHECK-NEXT:    call void @__copyprof_store_callback(ptr %dst, i64 %[[WIDE]])
; CHECK-NEXT:    call void @llvm.memmove.p0.p0.i32(ptr %dst, ptr %src, i32 %n, i1 false)

;; Tests that memcpy to a non-default address space is not instrumented.
define void @test_memcpy_addrspace(ptr addrspace(1) %dst, ptr %src) {
entry:
  call void @llvm.memcpy.p1.p0.i64(ptr addrspace(1) %dst, ptr %src, i64 16, i1 false)
  ret void
}
; CHECK-LABEL: define void @test_memcpy_addrspace(ptr addrspace(1) %dst, ptr %src)
; CHECK-NOT:     call void @__copyprof_store_callback
; CHECK:         call void @llvm.memcpy.p1.p0.i64
; CHECK-NEXT:    ret void

;; Tests that atomicrmw is instrumented with the operand size.
define void @test_atomicrmw(ptr %a) {
entry:
  %v = atomicrmw add ptr %a, i32 1 monotonic
  ret void
}
; CHECK-LABEL: define void @test_atomicrmw(ptr %a)
; CHECK:         call void @__copyprof_store_callback(ptr %a, i64 4)
; CHECK-NEXT:    %{{.*}} = atomicrmw add ptr %a, i32 1 monotonic

;; Tests that cmpxchg is conservatively instrumented (even though a failed
;; cmpxchg writes nothing).
define void @test_cmpxchg(ptr %a) {
entry:
  %v = cmpxchg ptr %a, i32 0, i32 1 monotonic monotonic
  ret void
}
; CHECK-LABEL: define void @test_cmpxchg(ptr %a)
; CHECK:         call void @__copyprof_store_callback(ptr %a, i64 4)
; CHECK-NEXT:    %{{.*}} = cmpxchg ptr %a, i32 0, i32 1 monotonic monotonic

;; Tests that a masked store is instrumented with the full vector size.
define void @test_masked_store(ptr %a, <4 x i32> %v, <4 x i1> %m) {
entry:
  call void @llvm.masked.store.v4i32.p0(<4 x i32> %v, ptr %a, i32 4, <4 x i1> %m)
  ret void
}
; CHECK-LABEL: define void @test_masked_store(ptr %a, <4 x i32> %v, <4 x i1> %m)
; CHECK:         call void @__copyprof_store_callback(ptr %a, i64 16)
; CHECK-NEXT:    call void @llvm.masked.store.v4i32.p0(<4 x i32> %v, ptr align 4 %a, <4 x i1> %m)

;; Tests that a scalable masked store is skipped like a scalable store.
define void @test_masked_store_scalable(ptr %a, <vscale x 4 x i32> %v, <vscale x 4 x i1> %m) {
entry:
  call void @llvm.masked.store.nxv4i32.p0(<vscale x 4 x i32> %v, ptr %a, i32 4, <vscale x 4 x i1> %m)
  ret void
}
; CHECK-LABEL: define void @test_masked_store_scalable(ptr %a, <vscale x 4 x i32> %v, <vscale x 4 x i1> %m)
; CHECK-NOT:     call void @__copyprof_store_callback
; CHECK:         call void @llvm.masked.store.nxv4i32.p0
; CHECK-NEXT:    ret void

;; Tests that an unlowered libc memcpy call is instrumented like the intrinsic.
define void @test_libc_memcpy_call(ptr %dst, ptr %src, i64 %n) {
entry:
  call ptr @memcpy(ptr %dst, ptr %src, i64 %n)
  ret void
}
; CHECK-LABEL: define void @test_libc_memcpy_call(ptr %dst, ptr %src, i64 %n)
; CHECK:         call void @__copyprof_store_callback(ptr %dst, i64 %n)
; CHECK-NEXT:    call ptr @memcpy(ptr %dst, ptr %src, i64 %n)

;; Tests that an unlowered libc memset call is instrumented.
define void @test_libc_memset_call(ptr %dst, i64 %n) {
entry:
  call ptr @memset(ptr %dst, i32 0, i64 %n)
  ret void
}
; CHECK-LABEL: define void @test_libc_memset_call(ptr %dst, i64 %n)
; CHECK:         call void @__copyprof_store_callback(ptr %dst, i64 %n)
; CHECK-NEXT:    call ptr @memset(ptr %dst, i32 0, i64 %n)

;; Tests that a fortified __memcpy_chk call is instrumented (dst/len are still
;; operands 0 and 2).
define void @test_memcpy_chk_call(ptr %dst, ptr %src, i64 %n, i64 %dstlen) {
entry:
  call ptr @__memcpy_chk(ptr %dst, ptr %src, i64 %n, i64 %dstlen)
  ret void
}
; CHECK-LABEL: define void @test_memcpy_chk_call(ptr %dst, ptr %src, i64 %n, i64 %dstlen)
; CHECK:         call void @__copyprof_store_callback(ptr %dst, i64 %n)
; CHECK-NEXT:    call ptr @__memcpy_chk(ptr %dst, ptr %src, i64 %n, i64 %dstlen)

declare ptr @memcpy(ptr, ptr, i64)
declare ptr @memset(ptr, i32, i64)
declare ptr @__memcpy_chk(ptr, ptr, i64, i64)
