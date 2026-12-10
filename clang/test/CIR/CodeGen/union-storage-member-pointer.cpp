// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --check-prefixes=LLVM,A64 --input-file=%t.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -emit-llvm %s -o %t-og.ll
// RUN: FileCheck --check-prefixes=LLVM,A64 --input-file=%t-og.ll %s
// RUN: %clang_cc1 -triple i686-linux-android26 -fclangir -emit-llvm %s -o %t-x86.ll
// RUN: FileCheck --check-prefixes=LLVM,X86 --input-file=%t-x86.ll %s
// RUN: %clang_cc1 -triple i686-linux-android26 -emit-llvm %s -o %t-x86-og.ll
// RUN: FileCheck --check-prefixes=LLVM,X86 --input-file=%t-x86-og.ll %s

struct S { int a, b; };
struct __attribute__((aligned(8))) A { int x; };

// The first member is a data member pointer, whose null value is -1, so the
// union is not zero-initializable and lowerUnion keeps that member as the
// storage type, although `big` has the same alignment and is larger.
union U { int S::*p; long long big[2]; };
struct E { U u; int tail; };

// The same, with an over-aligned member that adds padding beyond `big`.
union V { int S::*p; int big[3]; A a; };
struct F { V v; int tail; };

// lowerUnion keeps the first named member, here `p` after an unnamed
// bitfield, so the first CIR member is not the storage member.
union W { int : 7; int S::*p; A a; };
struct G { W w; int tail; };

int get_u_tail(E *e) { return e->tail; }
void copy_e(E *d, E *s) { *d = *s; }
int get_v_tail(F *f) { return f->tail; }
void copy_f(F *d, F *s) { *d = *s; }
int get_w_tail(G *g) { return g->tail; }
void copy_g(G *d, G *s) { *d = *s; }

// A64-DAG: %union.U = type { i64, [8 x i8] }
// A64-DAG: %struct.E = type { %union.U, i32 }
// A64-DAG: %union.V = type { i64, [8 x i8] }
// A64-DAG: %struct.F = type { %union.V, i32 }
// A64-DAG: %union.W = type { i64 }
// A64-DAG: %struct.G = type { %union.W, i32 }
// X86-DAG: %union.U = type { i32, [12 x i8] }
// X86-DAG: %struct.E = type { %union.U, i32 }
// X86-DAG: %union.V = type { i32, [12 x i8] }
// X86-DAG: %struct.F = type { %union.V, i32, [4 x i8] }
// X86-DAG: %union.W = type { i32, [4 x i8] }
// X86-DAG: %struct.G = type { %union.W, i32, [4 x i8] }

// LLVM-LABEL: define {{.*}} i32 @_Z10get_u_tailP1E(
// LLVM: getelementptr inbounds nuw %struct.E, ptr %{{.*}}, i32 0, i32 1
// LLVM-LABEL: define {{.*}} void @_Z6copy_eP1ES0_(
// A64: call void @llvm.memcpy.p0.p0.i64(ptr align 8 %{{.*}}, ptr align 8 %{{.*}}, i64 24, i1 false)
// X86: call void @llvm.memcpy.p0.p0.i32(ptr align 4 %{{.*}}, ptr align 4 %{{.*}}, i32 20, i1 false)
// LLVM-LABEL: define {{.*}} i32 @_Z10get_v_tailP1F(
// LLVM: getelementptr inbounds nuw %struct.F, ptr %{{.*}}, i32 0, i32 1
// LLVM-LABEL: define {{.*}} void @_Z6copy_fP1FS0_(
// A64: call void @llvm.memcpy.p0.p0.i64(ptr align 8 %{{.*}}, ptr align 8 %{{.*}}, i64 24, i1 false)
// X86: call void @llvm.memcpy.p0.p0.i32(ptr align 8 %{{.*}}, ptr align 8 %{{.*}}, i32 24, i1 false)
// LLVM-LABEL: define {{.*}} i32 @_Z10get_w_tailP1G(
// LLVM: getelementptr inbounds nuw %struct.G, ptr %{{.*}}, i32 0, i32 1
// LLVM-LABEL: define {{.*}} void @_Z6copy_gP1GS0_(
// A64: call void @llvm.memcpy.p0.p0.i64(ptr align 8 %{{.*}}, ptr align 8 %{{.*}}, i64 16, i1 false)
// X86: call void @llvm.memcpy.p0.p0.i32(ptr align 8 %{{.*}}, ptr align 8 %{{.*}}, i32 16, i1 false)
