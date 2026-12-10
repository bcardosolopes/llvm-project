// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -O2 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O2 -emit-llvm %s -o - | FileCheck %s
//
// `va_arg` of a 3-element vector classifies it by its AST size, padded to a
// power of 2, as the call lowering does: a vector of three floats or ints is
// 128 bits and read from the FP/SIMD register save area, three shorts are 64
// bits and read from it too, three chars are 32 bits and read from the general
// register area, and three doubles, 256 bits, by pointer.

typedef __builtin_va_list va_list;
typedef float F3 __attribute__((ext_vector_type(3)));
typedef float F3A4 __attribute__((ext_vector_type(3), aligned(4)));
typedef short S3 __attribute__((ext_vector_type(3)));
typedef char C3 __attribute__((ext_vector_type(3)));
typedef double D3 __attribute__((ext_vector_type(3)));

#define V(N, Ty)                                                               \
  Ty N(int n, ...) {                                                           \
    va_list ap;                                                                \
    __builtin_va_start(ap, n);                                                 \
    Ty r = __builtin_va_arg(ap, Ty);                                           \
    __builtin_va_end(ap);                                                      \
    return r;                                                                  \
  }

// CHECK-LABEL: define {{.*}}<3 x float> @f3(
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i64 28
// CHECK:         add nsw i32 %{{.*}}, 16
// CHECK:         ret <3 x float>
V(f3, F3)

// CHECK-LABEL: define {{.*}}<3 x float> @f3a4(
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i64 28
// CHECK:         add nsw i32 %{{.*}}, 16
// CHECK:         ret <3 x float>
V(f3a4, F3A4)

// CHECK-LABEL: define {{.*}}<3 x i16> @s3(
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i64 28
// CHECK:         add nsw i32 %{{.*}}, 16
// CHECK:         ret <3 x i16>
V(s3, S3)

// CHECK-LABEL: define {{.*}}<3 x i8> @c3(
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i64 24
// CHECK:         add nsw i32 %{{.*}}, 8
// CHECK:         ret <3 x i8>
V(c3, C3)
