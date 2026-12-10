// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -emit-llvm %s -o %t.ogcg.ll
// RUN: FileCheck --input-file=%t.ogcg.ll %s

// A union of one member has the same layout as the record CIRGen builds for
// its constant, so that constant keeps the union's type as a
// #cir.const_record. As the active member of an enclosing union, it must
// become a #cir.const_union (or keep the anonymous form): the verifier of
// #cir.const_union rejects a #cir.const_record of a union type.

union V {
  float f;
};
union U {
  int a[3];
  union V v;
};
union U g = {.v = {.f = 1.0f}};

union W {
  int i;
};
struct S {
  long long l;
  union {
    long long a[2];
    union W w;
  } u;
};
struct S s = {1, {.w = {.i = 2}}};

// CHECK: @g = {{.*}}global { %union.V, [8 x i8] } { %union.V { float 1.000000e+00 }, [8 x i8] zeroinitializer }
// CHECK: @s = {{.*}}global { i64, { %union.W, [12 x i8] } } { i64 1, { %union.W, [12 x i8] } { %union.W { i32 2 }, [12 x i8] zeroinitializer } }
