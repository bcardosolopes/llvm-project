// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -O1 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O1 -emit-llvm %s -o - | FileCheck %s
//
// `va_arg` of a homogeneous aggregate reads the FP/SIMD register save area,
// whose offset is `__vr_offs` at byte 28 of the `va_list`, for the same
// records the call lowering passes in FP/SIMD registers: `_Float16` with
// `__bf16`, an array of records, and empty members. A member of a vector
// type that is not a power of 2 in size is copied as the vector that fills
// its storage.

typedef __builtin_va_list va_list;

struct HBF { _Float16 a; __bf16 b; };
struct E {};
struct FE { struct E e[2]; float x, y; };
struct F2 { float x, y; };
struct FNN { struct F2 p[2]; };
typedef short v3s __attribute__((ext_vector_type(3)));
typedef float v2f __attribute__((vector_size(8)));
struct VV { v3s a; v2f b; };

// CHECK-LABEL: define {{.*}} @get_hbf(
// CHECK:         getelementptr inbounds nuw i8, ptr %{{.*}}, i64 28
struct HBF get_hbf(int n, ...) {
  va_list ap;
  __builtin_va_start(ap, n);
  struct HBF r = __builtin_va_arg(ap, struct HBF);
  __builtin_va_end(ap);
  return r;
}

// CHECK-LABEL: define {{.*}} @get_fe(
// CHECK:         getelementptr inbounds nuw i8, ptr %{{.*}}, i64 28
struct FE get_fe(int n, ...) {
  va_list ap;
  __builtin_va_start(ap, n);
  struct FE r = __builtin_va_arg(ap, struct FE);
  __builtin_va_end(ap);
  return r;
}

// CHECK-LABEL: define {{.*}} @get_fnn(
// CHECK:         getelementptr inbounds nuw i8, ptr %{{.*}}, i64 28
struct FNN get_fnn(int n, ...) {
  va_list ap;
  __builtin_va_start(ap, n);
  struct FNN r = __builtin_va_arg(ap, struct FNN);
  __builtin_va_end(ap);
  return r;
}

// CHECK-LABEL: define {{.*}} @get_vv(
// CHECK:         getelementptr inbounds nuw i8, ptr %{{.*}}, i64 28
// CHECK:         load <4 x i16>, ptr
// CHECK:         store <4 x i16>
// CHECK:         load <4 x i16>, ptr
// CHECK:         store <4 x i16>
struct VV get_vv(int n, ...) {
  va_list ap;
  __builtin_va_start(ap, n);
  struct VV r = __builtin_va_arg(ap, struct VV);
  __builtin_va_end(ap);
  return r;
}
