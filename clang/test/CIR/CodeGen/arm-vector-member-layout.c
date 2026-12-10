// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -target-feature +neon \
// RUN:   -fclangir -emit-cir -O1 %s -o - | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -target-feature +neon \
// RUN:   -fclangir -emit-llvm -O1 %s -o - | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -target-feature +neon \
// RUN:   -emit-llvm -O1 %s -o - | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -target-feature +neon \
// RUN:   -fclangir -emit-cir -O1 %s -o - | FileCheck %s --check-prefix=A64
// The path without the AST (cir-link) passes records as classic does.
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -target-feature +neon \
// RUN:   -fclangir -emit-cir -O1 -mllvm -cir-record-layout-facts %s -o %t.cir
// RUN: cir-translate --cir-to-llvmir %t.cir -o - | FileCheck %s --check-prefix=NOAST
// Without the facts, from CIR's own layout, which keeps the packedness.
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -target-feature +neon \
// RUN:   -fclangir -emit-cir -O1 %s -o %t.nofacts.cir
// RUN: cir-translate --cir-to-llvmir -cir-record-layout-facts-check=off \
// RUN:   %t.nofacts.cir -o - | FileCheck %s --check-prefix=NOAST

// armv7's data layout aligns a 128-bit vector to 8 (`v128:64:128`), while the
// C type is aligned to 16. Classic CodeGen gives a vector member that follows
// an 8-aligned end an explicit padding member, as LLVM would otherwise place
// it at 8. ClangIR's record layout took the vector's alignment as 16, saw no
// gap, and the lowered struct put the member at 8: `offsetof` said 16, the
// member access read offset 8, and a constant was 8 bytes short. The data
// layout's vector alignments are now in the dl_spec, keyed by a vector of
// bytes, and CIR's vector layout reads them. Whether a record is packed is
// still decided by each vector's natural alignment, so a record the source
// aligns below it stays packed and lowering without the AST sees that.

typedef signed char int8x16_t __attribute__((neon_vector_type(16)));
typedef float f4 __attribute__((vector_size(16)));
typedef float e4 __attribute__((ext_vector_type(4)));
typedef int8x16_t v8 __attribute__((aligned(8)));
typedef int e3i __attribute__((ext_vector_type(3)));

struct SN { char a[8]; int8x16_t v; };
struct SF { int x; f4 v; };
struct SE { double d; e4 v; char c; };
struct SR { char c[8]; v8 v; char d; };
struct R1 { int8x16_t v; } __attribute__((packed));
struct R2 { double d; struct R1 u; };
struct P { double f0[5]; int8x16_t f1; } __attribute__((packed));
union U { v8 v; char c[24]; };

// CIR-DAG: !cir.vector<16 x !cir.int<u, 8>> = dense<[64, 128]> : vector<2xi64>
// CIR-DAG: !rec_SN = !cir.record<struct "SN" padded {!cir.array<!s8i x 8>, !cir.array<!u8i x 8>, !cir.vector<16 x !s8i>}>
// CIR-DAG: !rec_SF = !cir.record<struct "SF" padded {!s32i, !cir.array<!u8i x 12>, !cir.vector<4 x !cir.float>}>
// CIR-DAG: !rec_SE = !cir.record<struct "SE" padded {!cir.double, !cir.array<!u8i x 8>, !cir.vector<4 x !cir.float>, !s8i, !cir.array<!u8i x 15>}>
// A vector the source aligns to 8 leaves the record packed, with no padding
// before the vector.
// CIR-DAG: !rec_SR = !cir.record<struct "SR" packed padded {!cir.array<!s8i x 8>, !cir.vector<16 x !s8i>, !s8i, !cir.array<!u8i x 7>}>
// CIR-DAG: !rec_R2 = !cir.record<struct "R2" packed {!cir.double, !rec_R1}>
// CIR-DAG: !rec_P = !cir.record<struct "P" packed {!cir.array<!cir.double x 5>, !cir.vector<16 x !s8i>}>
// CIR-DAG: !rec_U = !cir.record<union "U" packed padded {!cir.vector<16 x !s8i>, !cir.array<!s8i x 24>, !cir.array<!u8i x 8>}>
// aarch64 aligns the vectors to 16 itself.
// A64-DAG: !rec_SN = !cir.record<struct "SN" {!cir.array<!s8i x 8>, !cir.vector<16 x !s8i>}>
// A64-DAG: !rec_SF = !cir.record<struct "SF" {!s32i, !cir.vector<4 x !cir.float>}>

// LLVM: @gsn = {{.*}}constant {{.*}}{ [8 x i8] c"\01\02\03\04\05\06\07\08", [8 x i8] zeroinitializer, <16 x i8> <i8 9,
// LLVM-SAME: align 16
const struct SN gsn = {{1, 2, 3, 4, 5, 6, 7, 8},
                       {9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22,
                        23, 24}};
// A constant address into a global whose initializer holds a vector aligned
// to 8: the translation folds it with the target's own data layout.
// LLVM: @pz = {{.*}}global ptr getelementptr {{.*}}(i8, ptr @gi, i32 32)
union UV { v8 a; char c[24]; };
struct SV { double p; union UV v; char z; };
struct SV gi = {1.5, {.a = {1, 2, 3, 4}}, 9};
char *pz = &gi.z;
// A constant address into a union member that is not the union's storage
// member is a byte offset, as classic CodeGen's.
// LLVM: @pd = {{.*}}global ptr getelementptr {{.*}}(i8, ptr @gud, i32 48)
typedef double v2d __attribute__((vector_size(16)));
union UD { v2d d[2]; e3i e; };
union UD gud[3] = {[1] = {0}};
void *pd = &gud[1].d[1];
// LLVM: @arr = {{.*}}global [3 x %struct.SN] zeroinitializer, align 16
struct SN arr[3];

// LLVM-LABEL: @offN(
// LLVM: ret i32 16
int offN(void) { return __builtin_offsetof(struct SN, v); }
// LLVM-LABEL: @sizeN(
// LLVM: ret i32 32
int sizeN(void) { return sizeof(struct SN); }
// LLVM-LABEL: @readN(
// LLVM: getelementptr inbounds nuw i8, ptr %{{.*}}, i32 19
signed char readN(const struct SN *s) { return s->v[3]; }
// LLVM-LABEL: @readF(
// LLVM: getelementptr inbounds nuw i8, ptr %{{.*}}, i32 20
float readF(const struct SF *s) { return s->v[1]; }
// LLVM-LABEL: @readE(
// LLVM: getelementptr inbounds nuw i8, ptr %{{.*}}, i32 24
// LLVM: getelementptr inbounds nuw i8, ptr %{{.*}}, i32 32
float readE(const struct SE *s) { return s->v[2] + s->c; }
// LLVM-LABEL: @readR(
// LLVM: getelementptr inbounds nuw i8, ptr %{{.*}}, i32 11
// LLVM: getelementptr inbounds nuw i8, ptr %{{.*}}, i32 24
signed char readR(const struct SR *s) { return s->v[3] + s->d; }
// LLVM-LABEL: @readArr(
// LLVM: getelementptr inbounds %struct.SN, ptr @arr, i32 %{{.*}}
// LLVM: getelementptr inbounds nuw i8, ptr %{{.*}}, i32 18
signed char readArr(int i) { return arr[i].v[2]; }
// The array stride of a record holding a packed record is its size, 24.
// LLVM-LABEL: @putR2(
// LLVM: getelementptr inbounds nuw (i8, ptr @ga, i32 24)
struct R2 ga[3];
void putR2(const struct R2 *p) { ga[1] = *p; }
// So is a union's.
// LLVM-LABEL: @putU(
// LLVM: getelementptr inbounds nuw (i8, ptr @gu, i32 24)
union U gu[3];
void putU(const union U *p) { gu[1] = *p; }
// A union's storage member is the one RecordType itself takes as its
// largest, so its size agrees with the union's.
// LLVM-LABEL: @putR5(
// LLVM: getelementptr inbounds nuw (i8, ptr @g5, i32 32)
struct R4 { int8x16_t v; char c; };
union R5 { e3i a; struct R4 b; };
union R5 g5[3];
union R5 g5i = {.a = {1, 2, 3}};
void putR5(const union R5 *p) { g5[1] = *p; }
// A packed record passes by value with its alignment, 1.
// NOAST: define {{.*}}@takeP(i32 noundef %{{.*}}, [14 x i32] %
unsigned takeP(int a, struct P p) { return a + p.f1[3]; }
// LLVM-LABEL: @copySN(
// LLVM: call void @llvm.memcpy.p0.p0.i32(ptr {{.*}}align 16 {{.*}}, ptr {{.*}}align 16 {{.*}}, i32 32, i1 false)
struct SN copySN(const struct SN *s) { return *s; }
