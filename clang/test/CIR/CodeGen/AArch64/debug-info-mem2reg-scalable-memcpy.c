// REQUIRES: aarch64-registered-target

// A memcpy or memmove of a constant length into or out of a local of a
// scalable SVE vector type. Under full debug information without the CIRGen
// producer, which is what `-g3` gives a `-fclangir` compile, mem2reg runs on
// the lowered LLVM dialect. It compared the length with the size of the slot
// type, which has no fixed value, and stopped clang with "Cannot implicitly
// convert a scalable size to a fixed-width size", with and without
// assertions. Such a slot now stays in memory, and the code equals the code
// without `-g`.

// RUN: %clang --target=aarch64-linux-android29 -march=armv8-a+sve -O2 -fclangir -g3 -glldb -w -S -emit-llvm %s -o - | FileCheck %s
// RUN: %clang --target=aarch64-linux-android29 -march=armv8-a+sve -O2 -fclangir -w -S -emit-llvm %s -o - | FileCheck %s

// The slots stay in memory before LLVM's passes.
// RUN: %clang --target=aarch64-linux-android29 -march=armv8-a+sve -O2 -fclangir -g3 -glldb -w -S -emit-llvm -Xclang -disable-llvm-passes %s -o - | FileCheck %s --check-prefix=SLOT

typedef __SVInt32_t svint32_t;

svint32_t memcpy_in(svint32_t a) {
  svint32_t v;
  __builtin_memcpy(&v, &a, 16);
  return v;
}

svint32_t memmove_in(svint32_t a) {
  svint32_t v = a;
  __builtin_memmove(&v, &a, 16);
  return v;
}

void memcpy_out(int *p, svint32_t a) {
  svint32_t v = a;
  __builtin_memcpy(p, &v, 16);
}

// CHECK-LABEL: define {{.*}}<vscale x 4 x i32> @memcpy_in(
// CHECK: call void @llvm.memcpy.p0.p0.i64({{.*}}, i64 16, i1 false)
// CHECK: load <vscale x 4 x i32>
// CHECK-LABEL: define {{.*}}<vscale x 4 x i32> @memmove_in(
// CHECK: call void @llvm.memcpy.p0.p0.i64({{.*}}, i64 16, i1 false)
// CHECK: load <vscale x 4 x i32>
// CHECK-LABEL: define {{.*}}void @memcpy_out(
// CHECK: store <vscale x 4 x i32> %1
// CHECK: call void @llvm.memcpy.p0.p0.i64({{.*}}, i64 16, i1 false)

// SLOT-LABEL: define {{.*}} @memcpy_in(
// SLOT: alloca <vscale x 4 x i32>
// SLOT: call void @llvm.memcpy.p0.p0.i64({{.*}}, i64 16, i1 false)
// SLOT-LABEL: define {{.*}} @memmove_in(
// SLOT: alloca <vscale x 4 x i32>
// SLOT: call void @llvm.memmove.p0.p0.i64({{.*}}, i64 16, i1 false)
// SLOT-LABEL: define {{.*}} @memcpy_out(
// SLOT: alloca <vscale x 4 x i32>
// SLOT: call void @llvm.memcpy.p0.p0.i64({{.*}}, i64 16, i1 false)
