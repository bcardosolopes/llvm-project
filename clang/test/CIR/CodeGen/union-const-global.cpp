// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM

// A global initialized through a union member keeps its declared type, with a
// #cir.const_union that names the member, and its uses need no cast. It lowers
// to the same LLVM constant as before, when CIRGen gave the global the type of
// an anonymous record of the member and its padding.

union U { int i; float f; double d; };
struct S { int a; U u; int b; };

U u1 = {.f = 1.0f};
// CIR: cir.global external @u1 = #cir.const_union<1 = #cir.fp<1.000000e+00> : !cir.float> : !rec_U
// LLVM: @u1 = global { float, [4 x i8] } { float 1.000000e+00, [4 x i8] undef }, align 8

S s = {1, {.f = 2.0f}, 3};
// CIR: cir.global external @s = #cir.const_record<{#cir.int<1> : !s32i, #cir.const_union<1 = #cir.fp<2.000000e+00> : !cir.float> : !rec_U, #cir.int<3> : !s32i}> : !rec_S
// LLVM: @s = global { i32, [4 x i8], { float, [4 x i8] }, i32, [4 x i8] } { i32 1, [4 x i8] undef, { float, [4 x i8] } { float 2.000000e+00, [4 x i8] undef }, i32 3, [4 x i8] undef }, align 8

U arr[3] = {{.i = 1}, {.f = 2.0f}, {.d = 3.0}};
// CIR: cir.global external @arr = #cir.const_array<[#cir.const_union<0 = #cir.int<1> : !s32i> : !rec_U, #cir.const_union<1 = #cir.fp<2.000000e+00> : !cir.float> : !rec_U, #cir.const_union<2 = #cir.fp<3.000000e+00> : !cir.double> : !rec_U]> : !cir.array<!rec_U x 3>
// LLVM: @arr = global <{ { i32, [4 x i8] }, { float, [4 x i8] }, { double } }> <{ { i32, [4 x i8] } { i32 1, [4 x i8] undef }, { float, [4 x i8] } { float 2.000000e+00, [4 x i8] undef }, { double } { double 3.000000e+00 } }>, align 8

// Views of members index the declared type and keep their addresses.
int *pb = &s.b;
float *pf = &s.u.f;
double *pd = &arr[2].d;
// LLVM: @pb = global ptr getelementptr (i8, ptr @s, i64 16), align 8
// LLVM: @pf = global ptr getelementptr (i8, ptr @s, i64 8), align 8
// LLVM: @pd = global ptr getelementptr (i8, ptr @arr, i64 16), align 8

float get() { return u1.f; }
// CIR-LABEL: cir.func {{.*}} @_Z3getv()
// CIR: cir.get_global @u1 : !cir.ptr<!rec_U>
// CIR-NOT: cir.cast bitcast
// CIR: cir.get_member {{.*}}[1] {name = "f"} : !cir.ptr<!rec_U> -> !cir.ptr<!cir.float>
