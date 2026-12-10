// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -fclangir -O2 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -O2 -emit-llvm %s -o - | FileCheck %s
//
// On 32-bit ARM, which has no __int128, a 128-bit integer is a _BitInt(128):
// it is passed byval with the _BitInt alignment, 8, not 16, so its first two
// words go in r2 and r3 after one int, as classic clang passes them. Vectors
// over 128 bits are returned in memory (sret); smaller ones in registers.
// The callee writes that memory at the sret alignment, so a call whose result
// is stored to a less aligned place (a packed member, the pointee of an
// underaligned typedef) gets its own temporary, as classic clang does.

typedef unsigned _BitInt(128) U128;
typedef double D3 __attribute__((ext_vector_type(3)));
typedef float F8 __attribute__((ext_vector_type(8)));
typedef float F3 __attribute__((ext_vector_type(3)));

U128 gu;
D3 gd3;
F8 gf8;
F3 gf3;

long pu(int a, U128 x);

// CHECK-LABEL: define {{.*}}i32 @cu(
// CHECK:         call i32 @pu(i32 noundef 3, ptr noundef nonnull byval(i128) align 8
long cu(void) { return pu(3, gu); }

// CHECK-LABEL: define {{.*}}i32 @du(i32 noundef %{{.*}}, ptr {{.*}}byval(i128) align 8
long du(int a, U128 x) { return (long)x + a; }

// CHECK-LABEL: define {{.*}}void @rd3(ptr {{.*}}sret(<3 x double>) align 32
D3 rd3(void) { return gd3; }

// CHECK-LABEL: define {{.*}}void @rf8(ptr {{.*}}sret(<8 x float>) align 32
F8 rf8(void) { return gf8; }

// CHECK-LABEL: define {{.*}}<3 x float> @rf3()
F3 rf3(void) { return gf3; }

F8 ext8(void);
// CHECK-LABEL: define {{.*}}void @c8(
// CHECK:         call void @ext8(ptr {{.*}}sret(<8 x float>) align 32
void c8(F8 *p) { *p = ext8(); }

typedef int V8I __attribute__((vector_size(32)));
typedef int V8I4 __attribute__((vector_size(32), aligned(4)));
struct __attribute__((packed)) P { char c; V8I v; };
V8I rv(int);
V8I4 rv4(int);

// CHECK-LABEL: define {{.*}}void @tpacked(
// CHECK:         %[[T1:[a-z0-9.]+]] = alloca <8 x i32>, {{.*}}align 32
// CHECK:         call void @rv(ptr {{.*}}sret(<8 x i32>) align 32 %[[T1]],
void tpacked(struct P *p) { p->v = rv(3); }

// CHECK-LABEL: define {{.*}}void @tunder(
// CHECK:         %[[T2:[a-z0-9.]+]] = alloca <8 x i32>, {{.*}}align 32
// CHECK:         call void @rv4(ptr {{.*}}sret(<8 x i32>) align 32 %[[T2]],
void tunder(V8I4 *q) { *q = rv4(4); }
