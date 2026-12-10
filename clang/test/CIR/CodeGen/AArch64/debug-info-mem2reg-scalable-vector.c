// REQUIRES: aarch64-registered-target

// Locals of a scalable SVE vector type. Under full debug information without
// the CIRGen producer, which is what `-g3` gives a `-fclangir` compile,
// mem2reg runs on the lowered LLVM dialect. It used to ask for the fixed
// size of the slot type even when the slot was accessed only with its own
// type, which stopped clang with "Cannot implicitly convert a scalable size
// to a fixed-width size", with and without assertions. Such a slot is now
// promoted, and the code equals the code without `-g`.

// RUN: %clang --target=aarch64-linux-android29 -march=armv8-a+sve -O2 -fclangir -g3 -glldb -S -emit-llvm %s -o - | FileCheck %s
// RUN: %clang --target=aarch64-linux-android29 -march=armv8-a+sve -O2 -fclangir -S -emit-llvm %s -o - | FileCheck %s

// mem2reg promotes the slots before LLVM's passes.
// RUN: %clang --target=aarch64-linux-android29 -march=armv8-a+sve -O2 -fclangir -g3 -glldb -S -emit-llvm -Xclang -disable-llvm-passes %s -o - | FileCheck %s --check-prefix=SLOT

typedef __SVInt32_t svint32_t;

svint32_t sve_copy(svint32_t a) {
  svint32_t v = a;
  return v;
}

svint32_t sve_phi(int c, svint32_t a, svint32_t b) {
  svint32_t v = a;
  if (c)
    v = b;
  return v;
}

// CHECK-LABEL: define {{.*}}<vscale x 4 x i32> @sve_copy(
// CHECK-NOT: {{alloca|load|store}}
// CHECK: ret <vscale x 4 x i32> %0
// CHECK-LABEL: define {{.*}}<vscale x 4 x i32> @sve_phi(
// CHECK: select i1 %{{.*}}, <vscale x 4 x i32> %1, <vscale x 4 x i32> %2
// CHECK: ret <vscale x 4 x i32>

// SLOT-LABEL: define {{.*}} @sve_copy(
// SLOT-NOT: alloca
// SLOT: ret <vscale x 4 x i32> %0
// SLOT-LABEL: define {{.*}} @sve_phi(
// SLOT-NOT: alloca <vscale x 4 x i32>
// SLOT: phi <vscale x 4 x i32>
// SLOT: ret <vscale x 4 x i32>
