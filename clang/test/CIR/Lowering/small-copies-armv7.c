// RUN: %clang_cc1 -triple armv7a-unknown-linux-androideabi26 -fclangir -O0 -emit-llvm -mllvm -cir-lower-small-copies %s -o - | FileCheck %s
//
// On armv7, an 8-byte copy that claims only 2-byte alignment becomes an i64
// load and store with that alignment, not a raised one: the backend splits
// the under-aligned access, as it does for classic's InstCombine output. A
// record of one pointer copies as that pointer. A pointer and an integer
// also fit in 8 bytes here; an integer copy would hide the pointer, so that
// copy stays a memcpy.

struct __attribute__((packed, aligned(2))) S {
  unsigned short a, b, c, d;
};
struct W {
  unsigned short *p;
  unsigned short v;
};
struct D {
  int *p;
};

// CHECK-LABEL: define {{.*}}void @underAligned(
// CHECK: %[[V:.*]] = load i64, ptr %{{.*}}, align 2
// CHECK-NEXT: store i64 %[[V]], ptr %{{.*}}, align 2
// CHECK-NOT: memcpy
// CHECK: ret void
void underAligned(struct S *d, struct S *s) { *d = *s; }

// CHECK-LABEL: define {{.*}}void @pointerAndInteger(
// CHECK: call void @llvm.memcpy.p0.p0.i32(ptr align 4 %{{.*}}, ptr align 4 %{{.*}}, i32 8, i1 false)
void pointerAndInteger(struct W *d, struct W *s) { *d = *s; }

// CHECK-LABEL: define {{.*}}void @onePointer(
// CHECK: %[[DST:.*]] = load ptr, ptr %{{.*}}, align 4
// CHECK-NEXT: %[[SRC:.*]] = load ptr, ptr %{{.*}}, align 4
// CHECK-NEXT: %[[P:.*]] = load ptr, ptr %[[SRC]], align 4
// CHECK-NEXT: store ptr %[[P]], ptr %[[DST]], align 4
// CHECK-NOT: memcpy
// CHECK: ret void
void onePointer(struct D *d, struct D *s) { *d = *s; }
