; RUN: mlir-translate -import-llvm -split-input-file %s | FileCheck %s
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir \
; RUN:   | FileCheck --check-prefix=ROUNDTRIP %s

; `ptrtoaddr` (LLVM 22) imports as `llvm.ptrtoaddr`: the instruction, its
; vector form, and the constant expression, in a global's initializer and as
; an instruction's operand.

target datalayout = "p1:64:64:64:32"

@i_as0 = global i32 0
@i_as1 = addrspace(1) global i32 0

; CHECK-LABEL: llvm.mlir.global external @global_cast_as0()
; CHECK: %[[ADDR:.+]] = llvm.mlir.addressof @i_as0 : !llvm.ptr
; CHECK: %[[CAST:.+]] = llvm.ptrtoaddr %[[ADDR]] : !llvm.ptr to i64
; CHECK: llvm.return %[[CAST]] : i64
; ROUNDTRIP: @global_cast_as0 = global i64 ptrtoaddr (ptr @i_as0 to i64)
@global_cast_as0 = global i64 ptrtoaddr (ptr @i_as0 to i64)

; CHECK-LABEL: llvm.mlir.global external @global_cast_as1()
; CHECK: llvm.ptrtoaddr %{{.+}} : !llvm.ptr<1> to i32
; ROUNDTRIP: @global_cast_as1 = global i32 ptrtoaddr (ptr addrspace(1) @i_as1 to i32)
@global_cast_as1 = global i32 ptrtoaddr (ptr addrspace(1) @i_as1 to i32)

; CHECK-LABEL: llvm.func @test_as0
; CHECK-SAME: (%[[P:.+]]: !llvm.ptr)
; CHECK: %[[A:.+]] = llvm.ptrtoaddr %[[P]] : !llvm.ptr to i64
; CHECK: llvm.return %[[A]] : i64
; ROUNDTRIP-LABEL: define i64 @test_as0(
; ROUNDTRIP: ptrtoaddr ptr %{{.+}} to i64
define i64 @test_as0(ptr %p) {
  %addr = ptrtoaddr ptr %p to i64
  ret i64 %addr
}

; CHECK-LABEL: llvm.func @test_vec_as1
; CHECK: llvm.ptrtoaddr %{{.+}} : vector<2x!llvm.ptr<1>> to vector<2xi32>
; ROUNDTRIP-LABEL: define <2 x i32> @test_vec_as1(
; ROUNDTRIP: ptrtoaddr <2 x ptr addrspace(1)> %{{.+}} to <2 x i32>
define <2 x i32> @test_vec_as1(<2 x ptr addrspace(1)> %p) {
  %addr = ptrtoaddr <2 x ptr addrspace(1)> %p to <2 x i32>
  ret <2 x i32> %addr
}

; CHECK-LABEL: llvm.func @test_constexpr_operand
; CHECK: %[[G:.+]] = llvm.mlir.addressof @i_as0 : !llvm.ptr
; CHECK: %[[C:.+]] = llvm.ptrtoaddr %[[G]] : !llvm.ptr to i64
; CHECK: llvm.add %{{.+}}, %[[C]] : i64
; ROUNDTRIP-LABEL: define i64 @test_constexpr_operand(
; ROUNDTRIP: add i64 %{{.+}}, ptrtoaddr (ptr @i_as0 to i64)
define i64 @test_constexpr_operand(i64 %x) {
  %r = add i64 %x, ptrtoaddr (ptr @i_as0 to i64)
  ret i64 %r
}
