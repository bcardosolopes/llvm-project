// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s --check-prefix=A64
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s --check-prefix=A64
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s --check-prefix=X64
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s --check-prefix=X64
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -fclangir -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s --check-prefix=ARM
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s --check-prefix=ARM
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=O0
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=O0
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -fclangir -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=O0
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=O0
//
// FlattenCFG merges the returns of a function that loads its return slot
// into one block with one load. That load claims no more than the loads it
// replaces: a packed record coerced to an integer or an array of integers is
// loaded with the slot's alignment, as classic clang loads it. A replaced
// load without an alignment reads the slot itself, so a scalar whose typedef
// changes its alignment is loaded with the slot's too.

#pragma pack(push, 2)
struct P8 { int a, b; };
struct P16 { long long a, b; };
#pragma pack(pop)
struct __attribute__((packed)) P4 { char c; short s; char d; };

void fill(void *);

// A64-LABEL: define {{.*}}i64 @m1(
// A64:         load i64, ptr %{{.*}}, align 2
// X64-LABEL: define {{.*}}i64 @m1(
// X64:         load i64, ptr %{{.*}}, align 2
struct P8 m1(int k) {
  struct P8 a, b;
  fill(&a);
  fill(&b);
  if (k)
    return a;
  return b;
}

// A64-LABEL: define {{.*}}[2 x i64] @m2(
// A64:         load [2 x i64], ptr %{{.*}}, align 2
struct P16 m2(int k) {
  struct P16 a, b;
  fill(&a);
  fill(&b);
  if (k)
    return a;
  return b;
}

// A64-LABEL: define {{.*}}i32 @m3(
// A64:         load i32, ptr %{{.*}}, align 1
// ARM-LABEL: define {{.*}}i32 @m3(
// ARM:         load i32, ptr %{{.*}}, align 1
struct P4 m3(int k) {
  struct P4 a, b;
  fill(&a);
  fill(&b);
  if (k)
    return a;
  return b;
}

typedef long long L4 __attribute__((aligned(4)));
typedef int I16 __attribute__((aligned(16)));

// O0-LABEL: define {{.*}}i64 @l4(
// O0-NOT:     load i64, ptr %{{.*}}, align 8
// O0:         ret i64
L4 l4(char k, L4 a, L4 b) {
  if (k)
    return a;
  return b;
}

// O0-LABEL: define {{.*}}i32 @i16(
// O0-NOT:     load i32, ptr %{{.*}}, align 4
// O0:         ret i32
I16 i16(char k, I16 a, I16 b) {
  if (k)
    return a;
  return b;
}
