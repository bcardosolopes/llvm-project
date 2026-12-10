// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -std=c++20 -fclangir -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s --check-prefixes=CHECK,CIR
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -std=c++20 -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s --check-prefixes=CHECK,OGCG
//
// A byval record whose `alignas` is above the copy's alignment: ClangIR's
// callee copies it to an aligned local, so an access to a base class's member
// may claim the record's alignment; classic clang claims the copy's (see
// byval-align.c).

typedef int v4si __attribute__((vector_size(16)));

struct B0 { int b[4]; };
struct alignas(16) D2 : B0 { int w[16]; };

// CHECK-LABEL: define {{.*}}i32 @_Z2fbi2D2(
// CHECK-SAME:    ptr noundef byval(%struct.D2) align 4 %[[ARG:.*]])
// CIR:           %[[LOCAL:.*]] = alloca %struct.D2, {{.*}}align 16
// CIR:           call void @llvm.memcpy.p0.p0.i32(ptr align 16 %[[LOCAL]], ptr align 4 %[[ARG]], i32 80, i1 false)
// CIR:           load <4 x i32>, ptr %{{.*}}, align 16
// OGCG:          load <4 x i32>, ptr %{{.*}}, align 4
int fb(int a, D2 x) { return (*(v4si *)&x.b[0])[1] + a; }
