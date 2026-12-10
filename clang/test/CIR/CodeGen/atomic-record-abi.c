// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=A64
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=A64
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -fclangir -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=ARM
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=ARM
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=X64
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=X64
//
// An _Atomic record is passed and returned as its atomic type: an aggregate
// that is never a homogeneous aggregate, with the atomic alignment (its size
// rounded up to a power of 2, up to the target's atomic promote width: 16
// bytes on AArch64 and x86-64, 8 on ARM). Calls classify it as the
// definition does.

struct F2 { float a, b; };
struct D2 { double a, b; };
struct S8 { int x, y; };
struct S12 { int x, y, z; };

// A64-LABEL: define {{.*}}i64 @f2_d(i32 noundef %{{.*}}, i64 %{{.*}}, i32
// ARM-LABEL: define {{.*}}void @f2_d(ptr {{.*}}sret(%struct.F2) align 8 %{{.*}}, i32 noundef %{{.*}}, [1 x i64] %{{.*}}, i32
// X64-LABEL: define {{.*}}void @f2_d(ptr {{.*}}sret(%struct.F2) align 8 %{{.*}}, i32 noundef %{{.*}}, ptr {{.*}}byval(%struct.F2) align 8 %{{.*}}, i32
_Atomic struct F2 f2_d(int a, _Atomic struct F2 x, int b) { return x; }

// A64-LABEL: define {{.*}}i128 @d2_d(i32 noundef %{{.*}}, i128 %{{.*}}, i32
// X64-LABEL: define {{.*}}void @d2_d(ptr {{.*}}sret(%struct.D2) align 16 %{{.*}}, i32 noundef %{{.*}}, ptr {{.*}}byval(%struct.D2) align 16 %{{.*}}, i32
_Atomic struct D2 d2_d(int a, _Atomic struct D2 x, int b) { return x; }

// ARM-LABEL: define {{.*}}void @s8_d(ptr {{.*}}sret(%struct.S8) align 8 %{{.*}}, i32 noundef %{{.*}}, [1 x i64] %{{.*}}, i32
_Atomic struct S8 s8_d(int a, _Atomic struct S8 x, int b) { return x; }

_Atomic struct S12 s12_r(_Atomic struct S12 x);
// A64-LABEL: define {{.*}}void @s12_c(
// A64:         call i128 @s12_r(i128
// ARM-LABEL: define {{.*}}void @s12_c(
// ARM:         call void @s12_r(ptr {{.*}}sret(%struct.S12) align 4 %{{.*}}, [3 x i32]
// X64-LABEL: define {{.*}}void @s12_c(
// X64:         call void @s12_r(ptr {{.*}}sret({ %struct.S12, [4 x i8] }) align 16 %{{.*}}, ptr {{.*}}byval({ %struct.S12, [4 x i8] }) align 16
void s12_c(_Atomic struct S12 *p) { *p = s12_r(*p); }

// A call through a function pointer classifies them the same way.
_Atomic struct D2 (*fd)(int, _Atomic struct D2);
long (*fs)(int, _Atomic struct S8);
// A64-LABEL: define {{.*}}i128 @cd(
// A64:         call i128 %{{.*}}(i32 noundef 1, i128
// X64-LABEL: define {{.*}}void @cd(
// X64:         call void %{{.*}}(ptr {{.*}}sret(%struct.D2) align 16 %{{.*}}, i32 noundef 1, ptr {{.*}}byval(%struct.D2) align 16
_Atomic struct D2 cd(_Atomic struct D2 x) { return fd(1, x); }
// ARM-LABEL: define {{.*}}i32 @cs(
// ARM:         call i32 %{{.*}}(i32 noundef 7, [1 x i64]
long cs(_Atomic struct S8 x) { return fs(7, x); }
