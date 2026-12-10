// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -fclangir -O2 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -O2 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -fclangir -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=O0
//
// A typedef can raise a record's alignment above the one the ABI gives its
// sret pointer (8 here). The callee writes the sret memory at the sret's
// alignment, not the record's; ClangIR keeps the return slot as a local at
// the record's alignment and copies it out at the sret's, once, in the
// function's shared return. A musttail call writes the sret memory itself.

struct R24 { long long a, b, c; };
typedef struct R24 R32 __attribute__((aligned(32)));
typedef float V4 __attribute__((vector_size(16)));
struct HV { V4 a, b; };
typedef struct HV HV64 __attribute__((aligned(64)));

R32 g;
HV64 gh;

// CHECK-LABEL: define {{.*}}void @get(ptr {{.*}}sret(%struct.R24) align 8
// CHECK-NOT:     store {{.*}}, align 32
// CHECK-NOT:     memcpy{{.*}}(ptr {{.*}}align 32 {{.*}}%{{[a-z0-9.]+}}, ptr {{.*}}@g
// CHECK:         ret void
// O0-LABEL: define {{.*}}void @get(
// O0-SAME:    ptr {{.*}}sret(%struct.R24) align 8 %[[RES:[0-9]+]])
// O0:         %[[SLOT:[0-9]+]] = alloca %struct.R24, i64 1, align 32
// O0:         call void @llvm.memcpy.p0.p0.i32(ptr align 8 %[[RES]], ptr align 32 %[[SLOT]], i32 24, i1 false)
R32 get(void) { return g; }

// CHECK-LABEL: define {{.*}}void @pick(ptr {{.*}}sret(%struct.R24) align 8
// CHECK-NOT:     store {{.*}}, align 32
// CHECK:         ret void
R32 pick(R32 a, long k, R32 b) { return k ? a : b; }

// CHECK-LABEL: define {{.*}}void @mk(ptr {{.*}}sret(%struct.R24) align 8
// CHECK-NOT:     store {{.*}}, align 32
// CHECK:         ret void
R32 mk(long long x) {
  R32 r;
  r.a = x;
  r.b = x + 1;
  r.c = x + 2;
  return r;
}

// CHECK-LABEL: define {{.*}}void @geth(ptr {{.*}}sret(%struct.HV) align 16
// CHECK-NOT:     store {{.*}}, align 64
// CHECK-NOT:     store {{.*}}, align 32
// CHECK:         ret void
HV64 geth(void) { return gh; }

// A call result returned as is is still written straight into the sret memory.
// CHECK-LABEL: define {{.*}}void @fwd(
// CHECK-NOT:     alloca
// CHECK:         call void @ext(ptr {{.*}}sret(%struct.R24) align 8 %{{[a-z0-9.]+}})
// CHECK-NOT:     alloca
// CHECK:         ret void
R32 ext(void);
R32 fwd(void) { return ext(); }

struct SLb { long long a[4]; };
typedef struct SLb SL __attribute__((aligned(16)));
SL gsl;
SL mksl(int k);
// CHECK-LABEL: define {{.*}}void @mtx(
// CHECK-SAME:    ptr {{.*}}sret(%struct.SLb) align 8 %[[R:[a-z0-9.]+]],
// CHECK-NOT:     align 16 dereferenceable({{[0-9]+}}) %[[R]],
// CHECK-NOT:     ptr %[[R]], align 16
// CHECK:         musttail call void @mksl(ptr {{.*}}sret(%struct.SLb) align 8 %[[R]],
// CHECK-NOT:     align 16 dereferenceable({{[0-9]+}}) %[[R]],
// CHECK-NOT:     ptr %[[R]], align 16
// CHECK:         {{^}}}
SL mtx(int k) {
  if (k > 2) {
    SL r = gsl;
    r.a[0] += k;
    return r;
  }
  __attribute__((musttail)) return mksl(k);
}
