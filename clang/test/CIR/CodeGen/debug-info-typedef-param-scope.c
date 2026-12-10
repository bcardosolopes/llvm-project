// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -fclangir \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm.cir.ll
// RUN: FileCheck --input-file=%t.arm.cir.ll %s
// RUN: FileCheck --input-file=%t.arm.cir.ll %s --check-prefix=ARM32
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm.ogcg.ll
// RUN: FileCheck --input-file=%t.arm.ogcg.ll %s
// RUN: FileCheck --input-file=%t.arm.ogcg.ll %s --check-prefix=ARM32
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -fclangir \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm64.cir.ll
// RUN: FileCheck --input-file=%t.arm64.cir.ll %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm64.ogcg.ll
// RUN: FileCheck --input-file=%t.arm64.ogcg.ll %s

// A parameter or local whose type is a typedef, an enum, or a pointer,
// array or const type over one gets that type from the repair of the debug
// types after translation. The repair holds for that variable only: the
// other parameters and locals with the underlying type keep it, in the same
// function and in later ones, as classic CodeGen gives them.

typedef int i32;
typedef long long i64;

int f32(int a, i32 c) {
  int x = a;
  i32 y = c;
  int z = y;
  return x + z;
}

long long f64(long long a, i64 c) {
  long long x = a;
  i64 y = c;
  long long z = y;
  return x + z;
}

long long g64(long long a) {
  i64 y = a;
  long long z = y;
  return z;
}

long long fptr(i64 *p, long long *q) {
  long long *r = q;
  return *p + *r;
}

long long fconst(const i64 c, long long a) {
  long long x = a;
  return c + x;
}

long long fparen(i64(c), long long a) {
  long long x = a;
  return c + x;
}

long long farr(long long a) {
  i64 t[2] = {a, a};
  long long u[2] = {a, a};
  return t[0] + u[1];
}

enum Color { Red, Green };

unsigned fenum(unsigned a, enum Color c) {
  unsigned x = a;
  return x + c;
}

unsigned genum(unsigned a) {
  enum Color c = Green;
  unsigned x = a;
  return x + c;
}

// CHECK-DAG: ![[INT:[0-9]+]] = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
// CHECK-DAG: ![[I32:[0-9]+]] = !DIDerivedType(tag: DW_TAG_typedef, name: "i32",{{.*}} baseType: ![[INT]])
// CHECK-DAG: ![[F32:[0-9]+]] = distinct !DISubprogram(name: "f32",
// CHECK-DAG: !DILocalVariable(name: "a", arg: 1, scope: ![[F32]],{{.*}} type: ![[INT]])
// CHECK-DAG: !DILocalVariable(name: "c", arg: 2, scope: ![[F32]],{{.*}} type: ![[I32]])
// CHECK-DAG: !DILocalVariable(name: "x", scope: ![[F32]],{{.*}} type: ![[INT]])
// CHECK-DAG: !DILocalVariable(name: "y", scope: ![[F32]],{{.*}} type: ![[I32]])
// CHECK-DAG: !DILocalVariable(name: "z", scope: ![[F32]],{{.*}} type: ![[INT]])

// CHECK-DAG: ![[I64:[0-9]+]] = !DIDerivedType(tag: DW_TAG_typedef, name: "i64",{{.*}} baseType: ![[LL:[0-9]+]])
// CHECK-DAG: ![[LL]] = !DIBasicType(name: "{{long|long long}}", size: 64, encoding: DW_ATE_signed)
// CHECK-DAG: ![[F64:[0-9]+]] = distinct !DISubprogram(name: "f64",
// CHECK-DAG: !DILocalVariable(name: "a", arg: 1, scope: ![[F64]],{{.*}} type: ![[LL]])
// CHECK-DAG: !DILocalVariable(name: "c", arg: 2, scope: ![[F64]],{{.*}} type: ![[I64]])
// CHECK-DAG: !DILocalVariable(name: "x", scope: ![[F64]],{{.*}} type: ![[LL]])
// CHECK-DAG: !DILocalVariable(name: "y", scope: ![[F64]],{{.*}} type: ![[I64]])
// CHECK-DAG: !DILocalVariable(name: "z", scope: ![[F64]],{{.*}} type: ![[LL]])
// CHECK-DAG: ![[G64:[0-9]+]] = distinct !DISubprogram(name: "g64",
// CHECK-DAG: !DILocalVariable(name: "a", arg: 1, scope: ![[G64]],{{.*}} type: ![[LL]])
// CHECK-DAG: !DILocalVariable(name: "y", scope: ![[G64]],{{.*}} type: ![[I64]])
// CHECK-DAG: !DILocalVariable(name: "z", scope: ![[G64]],{{.*}} type: ![[LL]])

// CHECK-DAG: ![[PI64:[0-9]+]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[I64]], size: {{32|64}})
// CHECK-DAG: ![[PLL:[0-9]+]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[LL]], size: {{32|64}})
// CHECK-DAG: ![[FPTR:[0-9]+]] = distinct !DISubprogram(name: "fptr",
// CHECK-DAG: !DILocalVariable(name: "p", arg: 1, scope: ![[FPTR]],{{.*}} type: ![[PI64]])
// CHECK-DAG: !DILocalVariable(name: "q", arg: 2, scope: ![[FPTR]],{{.*}} type: ![[PLL]])
// CHECK-DAG: !DILocalVariable(name: "r", scope: ![[FPTR]],{{.*}} type: ![[PLL]])

// CHECK-DAG: ![[CI64:[0-9]+]] = !DIDerivedType(tag: DW_TAG_const_type, baseType: ![[I64]])
// CHECK-DAG: ![[FCONST:[0-9]+]] = distinct !DISubprogram(name: "fconst",
// CHECK-DAG: !DILocalVariable(name: "c", arg: 1, scope: ![[FCONST]],{{.*}} type: ![[CI64]])
// CHECK-DAG: !DILocalVariable(name: "a", arg: 2, scope: ![[FCONST]],{{.*}} type: ![[LL]])
// CHECK-DAG: !DILocalVariable(name: "x", scope: ![[FCONST]],{{.*}} type: ![[LL]])

// CHECK-DAG: ![[FPAREN:[0-9]+]] = distinct !DISubprogram(name: "fparen",
// CHECK-DAG: !DILocalVariable(name: "c", arg: 1, scope: ![[FPAREN]],{{.*}} type: ![[I64]])
// CHECK-DAG: !DILocalVariable(name: "a", arg: 2, scope: ![[FPAREN]],{{.*}} type: ![[LL]])
// CHECK-DAG: !DILocalVariable(name: "x", scope: ![[FPAREN]],{{.*}} type: ![[LL]])

// CHECK-DAG: ![[AI64:[0-9]+]] = !DICompositeType(tag: DW_TAG_array_type, baseType: ![[I64]], size: 128,
// CHECK-DAG: ![[ALL:[0-9]+]] = !DICompositeType(tag: DW_TAG_array_type, baseType: ![[LL]], size: 128,
// CHECK-DAG: ![[FARR:[0-9]+]] = distinct !DISubprogram(name: "farr",
// CHECK-DAG: !DILocalVariable(name: "a", arg: 1, scope: ![[FARR]],{{.*}} type: ![[LL]])
// CHECK-DAG: !DILocalVariable(name: "t", scope: ![[FARR]],{{.*}} type: ![[AI64]])
// CHECK-DAG: !DILocalVariable(name: "u", scope: ![[FARR]],{{.*}} type: ![[ALL]])

// CHECK-DAG: ![[UINT:[0-9]+]] = !DIBasicType(name: "unsigned int", size: 32, encoding: DW_ATE_unsigned)
// CHECK-DAG: ![[COLOR:[0-9]+]] = !DICompositeType(tag: DW_TAG_enumeration_type, name: "Color",
// CHECK-DAG: ![[FENUM:[0-9]+]] = distinct !DISubprogram(name: "fenum",
// CHECK-DAG: !DILocalVariable(name: "a", arg: 1, scope: ![[FENUM]],{{.*}} type: ![[UINT]])
// CHECK-DAG: !DILocalVariable(name: "c", arg: 2, scope: ![[FENUM]],{{.*}} type: ![[COLOR]])
// CHECK-DAG: !DILocalVariable(name: "x", scope: ![[FENUM]],{{.*}} type: ![[UINT]])
// CHECK-DAG: ![[GENUM:[0-9]+]] = distinct !DISubprogram(name: "genum",
// CHECK-DAG: !DILocalVariable(name: "a", arg: 1, scope: ![[GENUM]],{{.*}} type: ![[UINT]])
// CHECK-DAG: !DILocalVariable(name: "c", scope: ![[GENUM]],{{.*}} type: ![[COLOR]])
// CHECK-DAG: !DILocalVariable(name: "x", scope: ![[GENUM]],{{.*}} type: ![[UINT]])

// On armv7 both front ends name the 64-bit type `long long`.
// ARM32-DAG: ![[LL32:[0-9]+]] = !DIBasicType(name: "long long", size: 64, encoding: DW_ATE_signed)
// ARM32-DAG: !DIDerivedType(tag: DW_TAG_typedef, name: "i64",{{.*}} baseType: ![[LL32]])
