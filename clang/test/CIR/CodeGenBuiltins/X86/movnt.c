// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -target-feature +sse4a \
// RUN:   -O1 -fclangir -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -target-feature +sse4a \
// RUN:   -O1 -emit-llvm %s -o - | FileCheck %s --check-prefix=OGCG

// Verifies __builtin_ia32_movnti, __builtin_ia32_movnti64,
// __builtin_ia32_movntsd, and __builtin_ia32_movntss lower to align-1
// nontemporal stores matching classic CodeGen.

typedef double v2df __attribute__((vector_size(16)));
typedef float v4sf __attribute__((vector_size(16)));

void test_movnt(int *pi, long long *pl, double *pd, float *pf, int vi,
                long long vl, v2df vd, v4sf vf) {
  __builtin_ia32_movnti(pi, vi);
  __builtin_ia32_movnti64(pl, vl);
  __builtin_ia32_movntsd(pd, vd);
  __builtin_ia32_movntss(pf, vf);
}

// CHECK-LABEL: define dso_local void @test_movnt(
// CHECK: store i32 %{{.*}}, ptr %{{.*}}, align 1, !nontemporal ![[NT:[0-9]+]]
// CHECK: store i64 %{{.*}}, ptr %{{.*}}, align 1, !nontemporal ![[NT]]
// CHECK: %[[D:[0-9a-zA-Z_.]+]] = extractelement <2 x double> %{{.*}}, i64 0
// CHECK: store double %[[D]], ptr %{{.*}}, align 1, !nontemporal ![[NT]]
// CHECK: %[[F:[0-9a-zA-Z_.]+]] = extractelement <4 x float> %{{.*}}, i64 0
// CHECK: store float %[[F]], ptr %{{.*}}, align 1, !nontemporal ![[NT]]
// CHECK: ![[NT]] = !{i32 1}

// OGCG-LABEL: define dso_local void @test_movnt(
// OGCG: store i32 %{{.*}}, ptr %{{.*}}, align 1, !nontemporal ![[OGNT:[0-9]+]]
// OGCG: store i64 %{{.*}}, ptr %{{.*}}, align 1, !nontemporal ![[OGNT]]
// OGCG: %[[OD:[0-9a-zA-Z_.]+]] = extractelement <2 x double> %{{.*}}, i64 0
// OGCG: store double %[[OD]], ptr %{{.*}}, align 1, !nontemporal ![[OGNT]]
// OGCG: %[[OF:[0-9a-zA-Z_.]+]] = extractelement <4 x float> %{{.*}}, i64 0
// OGCG: store float %[[OF]], ptr %{{.*}}, align 1, !nontemporal ![[OGNT]]
// OGCG: ![[OGNT]] = !{i32 1}
