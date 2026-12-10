// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=OGCG

// A K&R definition receives a `_Bool` parameter promoted to `int`. Classic
// CodeGen truncates it to `i1`, keeping the low bit; ClangIR keeps the low bit
// too, with `(v & 1) != 0`. (CIRGen used to assert "unexpected promotion
// type".)

// CIR-LABEL: cir.func {{.*}}@kr3(%arg0: !s32i
// CIR: %[[ONE:.*]] = cir.const #cir.int<1> : !s32i
// CIR: %[[LOW:.*]] = cir.binop(and, %arg0, %[[ONE]]) : !s32i
// CIR: %[[B:.*]] = cir.cast int_to_bool %[[LOW]] : !s32i -> !cir.bool
// CIR: cir.store {{.*}}%[[B]], %{{.*}} : !cir.bool, !cir.ptr<!cir.bool>
// LLVM-LABEL: define {{.*}}i32 @kr3(i32 {{.*}}%0)
// LLVM: %[[LOW:.*]] = and i32 %0, 1
// LLVM: %[[B:.*]] = icmp ne i32 %[[LOW]], 0
// OGCG-LABEL: define {{.*}}i32 @kr3(i32 {{.*}}%0)
// OGCG: %b = trunc i32 %0 to i1
int kr3(b) _Bool b; { return b ? 11 : 22; }

// The other promoted kinds keep their casts.
// CIR-LABEL: cir.func {{.*}}@krc(
// CIR: cir.cast integral %{{.*}} : !s32i -> !s8i
// CIR: cir.cast integral %{{.*}} : !s32i -> !s16i
// CIR: cir.cast floating %{{.*}} : !cir.double -> !cir.float
// CIR: cir.cast int_to_bool
int krc(c, s, f, b) char c; short s; float f; _Bool b;
{ return c + s + (int)(f * 2) + (b ? 1000 : 2000); }

int use(void) { return kr3(2) + krc(1, 2, 1.5, 1); }
