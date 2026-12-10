// REQUIRES: aarch64-registered-target, arm-registered-target

// Locals of vector types whose LLVM size is not their size in MLIR's data
// layout: a non-power-of-two element count (`float3`, `char3`) or elements
// narrower than a byte (`bool8`). Under full debug information without the
// CIRGen producer, which is what `-g3` gives a `-fclangir` compile, mem2reg
// runs on the lowered LLVM dialect. It used to convert such a slot to its
// access type through an integer of the data layout size, an invalid
// bitcast: an asserting clang aborted in the translation to LLVM IR, and one
// without assertions passed invalid IR to the optimizer. Such a slot now
// stays in memory for LLVM to promote, and the code equals the code without
// `-g`.

// RUN: %clang --target=aarch64-linux-android29 -O2 -fclangir -g3 -glldb -S -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,A64
// RUN: %clang --target=aarch64-linux-android29 -O2 -fclangir -S -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,A64
// RUN: %clang --target=armv7a-linux-androideabi29 -O2 -fclangir -g3 -glldb -S -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,ARM
// RUN: %clang --target=armv7a-linux-androideabi29 -O2 -fclangir -S -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,ARM

// The lowered IR before LLVM's passes keeps the slots.
// RUN: %clang --target=aarch64-linux-android29 -O2 -fclangir -g3 -glldb -S -emit-llvm -Xclang -disable-llvm-passes %s -o - | FileCheck %s --check-prefix=SLOT

typedef float float3 __attribute__((ext_vector_type(3)));
typedef char char3 __attribute__((ext_vector_type(3)));
typedef _Bool bool8 __attribute__((ext_vector_type(8)));
typedef int int8 __attribute__((ext_vector_type(8)));

float3 g3;

void glob3(int c) {
  float3 v = g3;
  if (c)
    v.x = 9.0f;
  g3 = v;
}

float3 loop3(int n, float3 a) {
  float3 acc = a;
  for (int i = 0; i < n; ++i)
    acc = acc * a + (float3){1.0f, 2.0f, 3.0f};
  return acc;
}

char3 cphi3(int c, char3 a) {
  char3 v = a;
  if (c)
    v = v * 3;
  return v;
}

int bool8f(int c, bool8 m, bool8 n) {
  bool8 v = m;
  if (c)
    v = n;
  return v[0] + v[3] * 2 + v[7] * 4;
}

// Reduced from builtin-masked.c.
int8 masked_load(bool8 m, int *p) {
  return __builtin_masked_load(m, p);
}

// SLOT-LABEL: define {{.*}} @glob3(
// SLOT: alloca <3 x float>
// SLOT-NOT: bitcast {{.*}} to <3 x float>
// SLOT-LABEL: define {{.*}} @loop3(
// SLOT-NOT: bitcast {{.*}} to <3 x float>
// SLOT-LABEL: define {{.*}} @cphi3(
// SLOT-NOT: bitcast {{.*}} to <3 x i8>
// SLOT-LABEL: define {{.*}} @bool8f(
// SLOT: alloca <8 x i1>
// SLOT-NOT: bitcast i64 {{.*}} to <8 x i1>
// SLOT-LABEL: define {{.*}} @masked_load(
// SLOT: alloca <8 x i1>
// SLOT-NOT: bitcast i64 {{.*}} to <8 x i1>
// SLOT: call <8 x i32> @llvm.masked.load

// CHECK-LABEL: define {{.*}}void @glob3(
// CHECK: load <4 x float>, ptr @g3
// CHECK: insertelement {{.*}} float 9.000000e+00, i64 0
// CHECK: store <4 x float> {{.*}}, ptr @g3
// CHECK: ret void

// CHECK-LABEL: define {{.*}} @loop3(
// CHECK: call <3 x float> @llvm.fmuladd.v3f32(
// CHECK: ret <3 x float>

// CHECK-LABEL: define {{.*}} @cphi3(
// CHECK: mul <3 x i8>
// CHECK: select i1
// CHECK: ret

// CHECK-LABEL: define {{.*}} @bool8f(
// A64: select i1 %{{.*}}, i16
// ARM: select i1 %{{.*}}, <8 x i1>
// CHECK: ret i32

// CHECK-LABEL: define {{.*}} @masked_load(
// CHECK: call <8 x i32> @llvm.masked.load.v8i32.p0(
// CHECK: ret
