// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s
//
// A homogeneous aggregate returned in FP/SIMD registers is loaded from the
// function's return slot with the slot's alignment, not with its LLVM type's:
// a `#pragma pack(2)` record of floats is loaded at align 2, also when several
// returns are merged into one.

struct F2 { float x, y; };
#pragma pack(push, 2)
struct PB { struct F2 p[2]; };
struct PD { double a, b; };
#pragma pack(pop)

void fill(void *);

// CHECK-LABEL: define {{.*}}%struct.PB @rpb()
// CHECK:         load %struct.PB, ptr %{{.*}}, align 2
struct PB rpb(void) { struct PB x; fill(&x); return x; }

// CHECK-LABEL: define {{.*}}%struct.PD @rpd()
// CHECK:         load %struct.PD, ptr %{{.*}}, align 2
struct PD rpd(void) { struct PD x; fill(&x); return x; }

// CHECK-LABEL: define {{.*}}%struct.PB @two(
// CHECK:         load %struct.PB, ptr %{{.*}}, align 2
struct PB two(int k) {
  struct PB a, b;
  fill(&a);
  fill(&b);
  if (k)
    return a;
  return b;
}
