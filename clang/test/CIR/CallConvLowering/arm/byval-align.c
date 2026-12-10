// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -fclangir -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s --check-prefixes=CHECK,CIR
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s --check-prefixes=CHECK,OGCG
//
// AAPCS passes a record larger than 64 bytes byval, aligned to its natural
// alignment clamped to [4, 8], ignoring an `aligned` attribute on the record.
// When the record is aligned more than its copy, ClangIR's callee copies the
// argument to a local with the record's alignment, since its accesses claim
// that alignment; classic clang copies only when a member makes the
// unadjusted alignment larger than 8, and otherwise claims the copy's.

struct __attribute__((aligned(16))) A { int v[20]; };
struct B { long long v[10]; };
struct __attribute__((aligned(32))) C { long long v[10]; };
struct E { int x __attribute__((aligned(16))); int v[20]; };
typedef int v4si __attribute__((vector_size(16)));

int g(struct E *);

// CHECK-LABEL: define {{.*}}i32 @take_a(
// CHECK-SAME:    i32 noundef %{{.*}}, ptr noundef byval(%struct.A) align 4 %{{.*}})
int take_a(int a, struct A x) { return x.v[3] + a; }

// CHECK-LABEL: define {{.*}}i32 @take_a_vec(
// CHECK-SAME:    ptr noundef byval(%struct.A) align 4 %[[ARG:.*]])
// CIR:           %[[LOCAL:.*]] = alloca %struct.A, {{.*}}align 16
// CIR:           call void @llvm.memcpy.p0.p0.i32(ptr align 16 %[[LOCAL]], ptr align 4 %[[ARG]], i32 80, i1 false)
// CIR:           load <4 x i32>, ptr %{{.*}}, align 16
// OGCG:          load <4 x i32>, ptr %{{.*}}, align 4
int take_a_vec(int a, struct A x) { return (*(v4si *)&x.v[4])[1] + a; }

// CHECK-LABEL: define {{.*}}i32 @take_b(
// CHECK-SAME:    i32 noundef %{{.*}}, ptr noundef byval(%struct.B) align 8 %{{.*}})
int take_b(int a, struct B x) { return (int)x.v[3] + a; }

// CHECK-LABEL: define {{.*}}i32 @take_c(
// CHECK-SAME:    i32 noundef %{{.*}}, ptr noundef byval(%struct.C) align 8 %{{.*}})
int take_c(int a, struct C x) { return (int)x.v[3] + a; }

// CHECK-LABEL: define {{.*}}i32 @take_e(
// CHECK-SAME:    i32 noundef %{{.*}}, ptr noundef byval(%struct.E) align 8 %[[ARG:.*]])
// CHECK:         %[[LOCAL:.*]] = alloca %struct.E, {{.*}}align 16
// CHECK:         call void @llvm.memcpy.p0.p0.i32(ptr align 16 %[[LOCAL]], ptr align 8 %[[ARG]], i32 96, i1 false)
// CHECK:         call i32 @g(ptr noundef %[[LOCAL]])
int take_e(int a, struct E x) { return g(&x) + a; }

// CHECK-LABEL: define {{.*}}i32 @call_a(
// CHECK:         call i32 @take_a(i32 noundef 1, ptr noundef byval(%struct.A) align 4 %{{.*}})
int call_a(struct A *p) { return take_a(1, *p); }
