// REQUIRES: arm-registered-target
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -fclangir -O2 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -O2 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -fclangir -O2 -S %s -o /dev/null
//
// `va_arg` of a vector, a complex value, a half-precision value or a
// `_BitInt` of an odd width reads it from the 4-byte argument slots as classic
// clang does: by its padded size, with its alignment bounded to [4, 8], or by
// pointer when it is an illegal vector over 16 bytes (3-element vectors are
// legal on Android). LLVM's own `va_arg` cannot read most of these on ARM, and
// reads an `i33` to `i127` in words 8 bytes apart.

typedef __builtin_va_list va_list;
typedef float F3 __attribute__((ext_vector_type(3)));
typedef char C3 __attribute__((ext_vector_type(3)));
typedef float F5 __attribute__((ext_vector_type(5)));
typedef float F1 __attribute__((ext_vector_type(1)));
typedef _Float16 H4 __attribute__((ext_vector_type(4)));

#define V(N, Ty)                                                               \
  Ty N(int n, ...) {                                                           \
    va_list ap;                                                                \
    __builtin_va_start(ap, n);                                                 \
    Ty r = __builtin_va_arg(ap, Ty);                                           \
    __builtin_va_end(ap);                                                      \
    return r;                                                                  \
  }

// CHECK-LABEL: define {{.*}}@f3(
// CHECK:         call align 8 ptr @llvm.ptrmask.p0.i32(ptr {{.*}}, i32 -8)
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i32 16
V(f3, F3)

// CHECK-LABEL: define {{.*}}@c3(
// CHECK-NOT:     ptrmask
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i32 4
V(c3, C3)

// CHECK-LABEL: define {{.*}}@f5(
// CHECK:         %[[SLOT:.*]] = load ptr, ptr %{{.*}}, align 4
// CHECK:         load ptr, ptr %[[SLOT]], align 4
V(f5, F5)

// CHECK-LABEL: define {{.*}}@f1(
// CHECK-NOT:     va_arg
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i32 4
V(f1, F1)

// CHECK-LABEL: define {{.*}}@h4(
// CHECK-NOT:     va_arg
// CHECK:         call align 8 ptr @llvm.ptrmask.p0.i32(ptr {{.*}}, i32 -8)
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i32 8
V(h4, H4)

// CHECK-LABEL: define {{.*}}@cd(
// CHECK-NOT:     va_arg
// CHECK:         call align 8 ptr @llvm.ptrmask.p0.i32(ptr {{.*}}, i32 -8)
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i32 16
V(cd, _Complex double)

// CHECK-LABEL: define {{.*}}@ci(
// CHECK-NOT:     va_arg
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i32 8
V(ci, _Complex int)

// CHECK-LABEL: define {{.*}}@hf(
// CHECK-NOT:     va_arg
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i32 4
V(hf, _Float16)

// CHECK-LABEL: define {{.*}}@b33(
// CHECK-NOT:     va_arg
// CHECK:         call align 8 ptr @llvm.ptrmask.p0.i32(ptr {{.*}}, i32 -8)
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i32 8
V(b33, _BitInt(33))

// CHECK-LABEL: define {{.*}}@b96(
// CHECK-NOT:     va_arg
// CHECK:         call align 8 ptr @llvm.ptrmask.p0.i32(ptr {{.*}}, i32 -8)
// CHECK:         getelementptr inbounds {{.*}}i8, ptr %{{.*}}, i32 16
V(b96, unsigned _BitInt(96))
