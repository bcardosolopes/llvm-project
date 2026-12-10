// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -fclangir -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -O2 -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s
//
// `va_arg` of a union copies the argument with memcpy, as classic CodeGen
// does, also when the result is then copied without its tail padding into a
// member. A load and a store of the whole union would drop the bytes that are
// padding in the union's LLVM type but data in another member.

typedef __builtin_va_list va_list;

struct E {};
struct E2 : E {};

#pragma pack(push, 2)
struct S9 : E { char m0; double m1[2]; E2 m2[2]; };
struct P9 : E { char m0; double m1; };
#pragma pack(pop)

struct S10 { double m0[1]; float m1; };
struct S11 { double m0; };

// 24 bytes, passed indirectly.
union S8 { S9 m0; S10 m1; S11 m2[1][2]; };
struct O { char c; S8 m; };

// 10 bytes, passed in general registers.
union UD { P9 a; S11 b; char c[10]; };
struct OD { char c; UD m; };

// CHECK-LABEL: define {{.*}}@_Z8indirectP1Oiz(
// CHECK-NOT:     {{load|store}} %union.S8
// CHECK:         call void @llvm.memcpy.p0.p0.i64(ptr align 8 %{{.*}}, ptr align 8 %{{.*}}, i64 20,
// CHECK-NOT:     {{load|store}} %union.S8
// CHECK:         ret void
void indirect(O *o, int n, ...) {
  va_list ap;
  __builtin_va_start(ap, n);
  o->m = __builtin_va_arg(ap, S8);
  __builtin_va_end(ap);
}

// CHECK-LABEL: define {{.*}}@_Z6directP2ODiz(
// CHECK-NOT:     {{load|store}} %union.UD
// CHECK:         call void @llvm.memcpy.p0.p0.i64(ptr align 8 %{{.*}}, ptr align 8 %{{.*}}, i64 10,
// CHECK-NOT:     {{load|store}} %union.UD
// CHECK:         ret void
void direct(OD *o, int n, ...) {
  va_list ap;
  __builtin_va_start(ap, n);
  o->m = __builtin_va_arg(ap, UD);
  __builtin_va_end(ap);
}
