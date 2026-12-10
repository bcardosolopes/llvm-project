// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -O0 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O0 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -fclangir -O0 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -O0 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -O0 -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,X64CIR
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O0 -emit-llvm %s -o - | FileCheck %s
//
// A typedef can give a scalar a lower alignment than its type's in the data
// layout. The stores of a parameter into its slot and of a returned value into
// the return slot claim the slot's alignment, as classic clang's do. A return
// slot aligned more than its type gets no higher claim: it can become the
// caller's sret memory, which is aligned only as the ABI says.

typedef unsigned long long U4 __attribute__((aligned(4)));
typedef double D2 __attribute__((aligned(2)));

// CHECK-LABEL: define {{.*}}i64 @loop(
// CHECK-NOT:     store i64 {{.*}}, align 8
// CHECK:         ret i64
U4 loop(int n, U4 a) {
  for (int i = 0; i < n; ++i)
    if (i == 3)
      return a + i;
  return a;
}

// CHECK-LABEL: define {{.*}}double @d2(
// CHECK-NOT:     store double {{.*}}, align 8
// CHECK:         ret double
D2 d2(D2 a) { return a + 1; }

#ifdef __x86_64__
typedef _BitInt(256) B32 __attribute__((aligned(32)));
B32 g;
// X64CIR-LABEL: define {{.*}}void @get(ptr {{.*}}sret
// X64CIR-NOT:     store i256 {{.*}}, align 32
// X64CIR:         ret void
B32 get(void) { return g; }
#endif
