// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir \
// RUN:   -ftrivial-auto-var-init=zero -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir \
// RUN:   -ftrivial-auto-var-init=zero -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-linux-android29 \
// RUN:   -ftrivial-auto-var-init=zero -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM

// A union whose storage member (`d`) is not its first, initialized through
// each member, in a constant small enough for a memset and stores. CIRGen
// gives such a union's value the type of a record of the initialized member
// and the padding after it, so the store after the memset writes that
// member's value at the union's start, as in classic CodeGen. A union-typed
// constant lists a value per declared member, and its storage member's value
// at that member's index, which the union stores read.

union U { char c; double d; int i; };
struct B { long z[6]; union U u; };
void use(void *);

void via_i(void) { struct B b = {.u.i = 0x11223344}; use(&b); }
// CIR-LABEL: cir.func {{.*}} @via_i(
// CIR:         cir.libc.memset
// CIR:         %[[I:.*]] = cir.const #cir.int<287454020> : !s32i
// CIR:         cir.store {{.*}}%[[I]], %{{.*}} : !s32i, !cir.ptr<!s32i>
// LLVM-LABEL: define {{.*}} @via_i(
// LLVM:         call void @llvm.memset.p0.i64(ptr align 8 %{{.*}}, i8 0, i64 56, i1 false)
// LLVM:         store i32 287454020, ptr %{{.*}}, align 8

void via_d(void) { struct B b = {.u.d = 2.5}; use(&b); }
// CIR-LABEL: cir.func {{.*}} @via_d(
// CIR:         cir.libc.memset
// CIR:         %[[D:.*]] = cir.const #cir.fp<2.500000e+00> : !cir.double
// CIR:         cir.store {{.*}}%[[D]], %{{.*}} : !cir.double, !cir.ptr<!cir.double>
// LLVM-LABEL: define {{.*}} @via_d(
// LLVM:         call void @llvm.memset.p0.i64(ptr align 8 %{{.*}}, i8 0, i64 56, i1 false)
// LLVM:         store double 2.500000e+00, ptr %{{.*}}, align 8

void via_c(void) { struct B b = {.u.c = 7}; use(&b); }
// CIR-LABEL: cir.func {{.*}} @via_c(
// CIR:         cir.libc.memset
// CIR:         %[[C:.*]] = cir.const #cir.int<7> : !s8i
// CIR:         cir.store {{.*}}%[[C]], %{{.*}} : !s8i, !cir.ptr<!s8i>
// LLVM-LABEL: define {{.*}} @via_c(
// LLVM:         call void @llvm.memset.p0.i64(ptr align 8 %{{.*}}, i8 0, i64 56, i1 false)
// LLVM:         store i8 7, ptr %{{.*}}, align 8

void in_array(void) { union U a[8] = {[5].i = 9}; use(a); }
// CIR-LABEL: cir.func {{.*}} @in_array(
// CIR:         cir.libc.memset
// CIR:         %[[A:.*]] = cir.const #cir.int<9> : !s32i
// CIR:         cir.store {{.*}}%[[A]], %{{.*}} : !s32i, !cir.ptr<!s32i>
// LLVM-LABEL: define {{.*}} @in_array(
// LLVM:         call void @llvm.memset.p0.i64(ptr align 8 %{{.*}}, i8 0, i64 64, i1 false)
// LLVM:         store i32 9, ptr %{{.*}}, align 8
