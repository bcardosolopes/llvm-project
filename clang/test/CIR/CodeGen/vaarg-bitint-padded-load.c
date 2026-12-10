// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -O2 -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,A64
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O2 -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,A64
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -fclangir -O2 -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,ARM
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -O2 -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,ARM
//
// `va_arg` of a `_BitInt` of an odd width reads its padded integer and
// truncates it, as classic clang does: the caller leaves the bits above the
// width unspecified, so they must not reach the value.

typedef __builtin_va_list va_list;

// CHECK-LABEL: define {{.*}}i64 @u33(
// CHECK:         %[[V:[a-z0-9.]+]] = load i64, ptr %{{.*}}, align 8
// CHECK:         and i64 %[[V]], 8589934591
unsigned long long u33(int n, ...) {
  va_list ap;
  __builtin_va_start(ap, n);
  unsigned _BitInt(33) x = __builtin_va_arg(ap, unsigned _BitInt(33));
  __builtin_va_end(ap);
  return x;
}

// CHECK-LABEL: define {{.*}}i32 @u15(
// A64:           %[[W:[a-z0-9.]+]] = load i16, ptr %{{.*}}, align 8
// ARM:           %[[W:[a-z0-9.]+]] = load i16, ptr %{{.*}}, align 4
// CHECK:         and i16 %[[W]], 32767
unsigned u15(int n, ...) {
  va_list ap;
  __builtin_va_start(ap, n);
  unsigned _BitInt(15) x = __builtin_va_arg(ap, unsigned _BitInt(15));
  __builtin_va_end(ap);
  return x;
}
