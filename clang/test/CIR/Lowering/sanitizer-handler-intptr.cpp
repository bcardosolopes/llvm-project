// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi29 -fclangir -flto=full -flto-unit -fvisibility=hidden -fsanitize=signed-integer-overflow,shift-base,shift-exponent,cfi-icall,cfi-vcall -fsanitize-recover=signed-integer-overflow,shift-base,shift-exponent,cfi-icall,cfi-vcall -fsanitize-cfi-canonical-jump-tables -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,ARM32
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android29 -fclangir -flto=full -flto-unit -fvisibility=hidden -fsanitize=signed-integer-overflow,shift-base,shift-exponent,cfi-icall,cfi-vcall -fsanitize-recover=signed-integer-overflow,shift-base,shift-exponent,cfi-icall,cfi-vcall -fsanitize-cfi-canonical-jump-tables -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,ARM64

// A UBSan or CFI diagnostic handler takes its value arguments as `uptr`
// (`ValueHandle`), as wide as a pointer: i32 on armv7, i64 on aarch64. The
// declarations and the values the lowering makes for them have that width,
// so the call passes them in the registers the runtime reads.

int add(int a, int b) { return a + b; }
// CHECK-LABEL: define {{.*}} @_Z3addii(
// ARM32: call void @__ubsan_handle_add_overflow(ptr @{{.*}}, i32 %{{.*}}, i32 %{{.*}})
// ARM64: call void @__ubsan_handle_add_overflow(ptr @{{.*}}, i64 %{{.*}}, i64 %{{.*}})

int shl(int a, int b) { return a << b; }
// CHECK-LABEL: define {{.*}} @_Z3shlii(
// ARM32: call void @__ubsan_handle_shift_out_of_bounds(ptr @{{.*}}, i32 %{{.*}}, i32 %{{.*}})
// ARM64: call void @__ubsan_handle_shift_out_of_bounds(ptr @{{.*}}, i64 %{{.*}}, i64 %{{.*}})

typedef int (*fp)(int);
int icall(fp p) { return p(3); }
// CHECK-LABEL: define {{.*}} @_Z5icallPFiiE(
// ARM32: %[[P:.*]] = ptrtoint ptr %{{.*}} to i32
// ARM32: call void @__ubsan_handle_cfi_check_fail(ptr @{{.*}}, i32 %[[P]], i32 undef)
// ARM64: %[[P:.*]] = ptrtoint ptr %{{.*}} to i64
// ARM64: call void @__ubsan_handle_cfi_check_fail(ptr @{{.*}}, i64 %[[P]], i64 undef)

struct A { virtual int f(); };
int vcall(A *a) { return a->f(); }
// CHECK-LABEL: define {{.*}} @_Z5vcallP1A(
// ARM32: %[[VT:.*]] = ptrtoint ptr %{{.*}} to i32
// ARM32: %[[VALID:.*]] = zext i1 %{{.*}} to i32
// ARM32: call void @__ubsan_handle_cfi_check_fail(ptr @{{.*}}, i32 %[[VT]], i32 %[[VALID]])
// ARM64: %[[VT:.*]] = ptrtoint ptr %{{.*}} to i64
// ARM64: %[[VALID:.*]] = zext i1 %{{.*}} to i64
// ARM64: call void @__ubsan_handle_cfi_check_fail(ptr @{{.*}}, i64 %[[VT]], i64 %[[VALID]])

// ARM32-DAG: declare void @__ubsan_handle_add_overflow(ptr, i32, i32)
// ARM32-DAG: declare void @__ubsan_handle_shift_out_of_bounds(ptr, i32, i32)
// ARM32-DAG: declare void @__ubsan_handle_cfi_check_fail(ptr, i32, i32)
// ARM64-DAG: declare void @__ubsan_handle_add_overflow(ptr, i64, i64)
// ARM64-DAG: declare void @__ubsan_handle_shift_out_of_bounds(ptr, i64, i64)
// ARM64-DAG: declare void @__ubsan_handle_cfi_check_fail(ptr, i64, i64)
