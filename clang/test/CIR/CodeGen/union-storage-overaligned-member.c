// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --check-prefixes=CIR,CIR-A64 --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --check-prefixes=LLVM,A64 --input-file=%t.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -emit-llvm %s -o %t-og.ll
// RUN: FileCheck --check-prefixes=LLVM,A64 --input-file=%t-og.ll %s
// RUN: %clang_cc1 -triple i686-linux-android26 -fclangir -emit-cir %s -o %t-x86.cir
// RUN: FileCheck --check-prefixes=CIR,CIR-X86 --input-file=%t-x86.cir %s
// RUN: %clang_cc1 -triple i686-linux-android26 -fclangir -emit-llvm %s -o %t-x86.ll
// RUN: FileCheck --check-prefixes=LLVM,X86 --input-file=%t-x86.ll %s
// RUN: %clang_cc1 -triple i686-linux-android26 -emit-llvm %s -o %t-x86-og.ll
// RUN: FileCheck --check-prefixes=LLVM,X86 --input-file=%t-x86-og.ll %s

// A member of an over-aligned record type adds padding to the union, but the
// CIR record type of that member does not carry the attribute alignment, so
// the member sizes do not show which member is the storage. lowerUnion picks
// the highest alignment, then the largest size, and CIRGen records that
// member's index on the union type.

// The storage is `big` (12 bytes) followed by 4 bytes of padding, so the
// union is 16 bytes and `tail` is at offset 16, as in classic CodeGen.
struct __attribute__((aligned(8))) A { int x; };
union U { int i; struct A a; int big[3]; };
struct E { union U u; int tail; };

// On aarch64 the storage is `s` (24 bytes, 8-byte aligned), padded to 32
// bytes because `v` is 16-byte aligned. The 16-byte `v` plus the same
// padding gives a plausible size too, so only the recorded index tells them
// apart. On i686 `v` is the largest member of the highest alignment and the
// union needs no padding.
struct __attribute__((aligned(16))) V3 { float x, y, z; };
struct Str { void *a, *b, *c; };
union B { struct V3 v; struct Str s; char c; };
struct H { union B b; char which; };

void use(struct E *);

int get_tail(struct E *e) { return e->tail; }

void copy(struct E *d, struct E *s) { *d = *s; }

// A constant initializer of such a union.
void zero(void) {
  struct E e = {0};
  use(&e);
}

void set_which(struct H *h) { h->which = 1; }

void copy_b(union B *d, union B *s) { *d = *s; }

// CIR-DAG: !rec_U = !cir.record<union "U" padded storage 2 {!s32i, !rec_A, !cir.array<!s32i x 3>, !cir.array<!u8i x 4>}>
// CIR-A64-DAG: !rec_B = !cir.record<union "B" padded storage 1 {!rec_V3, !rec_Str, !s8i, !cir.array<!u8i x 8>}>
// CIR-X86-DAG: !rec_B = !cir.record<union "B" {!rec_V3, !rec_Str, !s8i}>

// LLVM-DAG: %union.U = type { [3 x i32], [4 x i8] }
// LLVM-DAG: %struct.E = type { %union.U, i32, [4 x i8] }
// A64-DAG: %union.B = type { %struct.Str, [8 x i8] }
// X86-DAG: %union.B = type { %struct.V3 }
// LLVM-DAG: %struct.H = type { %union.B, i8, [15 x i8] }
// LLVM-LABEL: define {{.*}} i32 @get_tail(
// LLVM: getelementptr inbounds nuw %struct.E, ptr %{{.*}}, i32 0, i32 1
// LLVM-LABEL: define {{.*}} void @copy(
// A64: call void @llvm.memcpy.p0.p0.i64(ptr align 8 %{{.*}}, ptr align 8 %{{.*}}, i64 24, i1 false)
// X86: call void @llvm.memcpy.p0.p0.i32(ptr align 8 %{{.*}}, ptr align 8 %{{.*}}, i32 24, i1 false)
// LLVM-LABEL: define {{.*}} void @zero(
// A64: call void @llvm.memset.p0.i64(ptr align 8 %{{.*}}, i8 0, i64 24, i1 false)
// X86: call void @llvm.memset.p0.i32(ptr align 8 %{{.*}}, i8 0, i32 24, i1 false)
// LLVM-LABEL: define {{.*}} void @set_which(
// LLVM: getelementptr inbounds nuw %struct.H, ptr %{{.*}}, i32 0, i32 1
// LLVM-LABEL: define {{.*}} void @copy_b(
// A64: call void @llvm.memcpy.p0.p0.i64(ptr align 16 %{{.*}}, ptr align 16 %{{.*}}, i64 32, i1 false)
// X86: call void @llvm.memcpy.p0.p0.i32(ptr align 16 %{{.*}}, ptr align 16 %{{.*}}, i32 16, i1 false)
