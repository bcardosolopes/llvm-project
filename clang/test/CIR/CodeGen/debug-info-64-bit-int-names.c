// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -fclangir \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm.cir.ll
// RUN: FileCheck --input-file=%t.arm.cir.ll %s --check-prefix=ARM32
// RUN: FileCheck --input-file=%t.arm.cir.ll %s --check-prefix=ARM32-NOT64
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm.ogcg.ll
// RUN: FileCheck --input-file=%t.arm.ogcg.ll %s --check-prefix=ARM32
// RUN: FileCheck --input-file=%t.arm.ogcg.ll %s --check-prefix=ARM32-NOT64
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -fclangir \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm64.cir.ll
// RUN: FileCheck --input-file=%t.arm64.cir.ll %s --check-prefix=ARM64
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm64.ogcg.ll
// RUN: FileCheck --input-file=%t.arm64.ogcg.ll %s --check-prefix=ARM64

// A debug type that the lowering builds from a ClangIR integer type knows
// only the width and the signedness. On armv7, where `long` has 32 bits, a
// 64-bit integer is a `long long` or an `unsigned long long`, as classic
// CodeGen names it, never a `long`.

long g_l;
unsigned long g_ul;
long long g_ll;
unsigned long long g_ull;
long long g_arr[2];
unsigned long long *g_p;

typedef long long i64;

struct S {
  long long ll;
  unsigned long long ull;
};

union U {
  long long ll;
  double d;
};

i64 twice(i64 c) { return c * 2; }

long long take(long long a, unsigned long long b, long l) {
  struct S s = {a, b};
  union U u;
  u.ll = a;
  long long ll = a + s.ll + u.ll + l;
  unsigned long long ull = b + s.ull;
  return ll + (long long)ull + g_arr[0] + (long long)*g_p;
}

// ARM32-DAG: ![[LL:[0-9]+]] = !DIBasicType(name: "long long", size: 64, encoding: DW_ATE_signed)
// ARM32-DAG: ![[ULL:[0-9]+]] = !DIBasicType(name: "unsigned long long", size: 64, encoding: DW_ATE_unsigned)
// ARM32-DAG: ![[L:[0-9]+]] = !DIBasicType(name: "long", size: 32, encoding: DW_ATE_signed)
// ARM32-DAG: !DIBasicType(name: "unsigned long", size: 32, encoding: DW_ATE_unsigned)
// ARM32-DAG: !DIGlobalVariable(name: "g_l",{{.*}} type: ![[L]]
// ARM32-DAG: !DIGlobalVariable(name: "g_ll",{{.*}} type: ![[LL]]
// ARM32-DAG: !DIGlobalVariable(name: "g_ull",{{.*}} type: ![[ULL]]
// ARM32-DAG: !DICompositeType(tag: DW_TAG_array_type, baseType: ![[LL]],
// ARM32-DAG: !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[ULL]],
// ARM32-DAG: !DIDerivedType(tag: DW_TAG_typedef, name: "i64",{{.*}} baseType: ![[LL]])
// ARM32-DAG: !DIDerivedType(tag: DW_TAG_member, name: "ll",{{.*}} baseType: ![[LL]],
// ARM32-DAG: !DIDerivedType(tag: DW_TAG_member, name: "ull",{{.*}} baseType: ![[ULL]],
// ARM32-DAG: !DILocalVariable(name: "a", arg: 1,{{.*}} type: ![[LL]])
// ARM32-DAG: !DILocalVariable(name: "b", arg: 2,{{.*}} type: ![[ULL]])
// ARM32-DAG: !DILocalVariable(name: "ll",{{.*}} type: ![[LL]])
// ARM32-DAG: !DILocalVariable(name: "ull",{{.*}} type: ![[ULL]])

// No 64-bit base type anywhere in the module is named `long` or
// `unsigned long`.
// ARM32-NOT64-NOT: !DIBasicType(name: "long", size: 64
// ARM32-NOT64-NOT: !DIBasicType(name: "unsigned long", size: 64

// On aarch64 `long` and `long long` both have 64 bits and keep their names.
// ARM64-DAG: ![[L64:[0-9]+]] = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
// ARM64-DAG: ![[UL64:[0-9]+]] = !DIBasicType(name: "unsigned long", size: 64, encoding: DW_ATE_unsigned)
// ARM64-DAG: ![[LL64:[0-9]+]] = !DIBasicType(name: "long long", size: 64, encoding: DW_ATE_signed)
// ARM64-DAG: ![[ULL64:[0-9]+]] = !DIBasicType(name: "unsigned long long", size: 64, encoding: DW_ATE_unsigned)
// ARM64-DAG: !DIGlobalVariable(name: "g_l",{{.*}} type: ![[L64]]
// ARM64-DAG: !DIGlobalVariable(name: "g_ul",{{.*}} type: ![[UL64]]
// ARM64-DAG: !DIGlobalVariable(name: "g_ll",{{.*}} type: ![[LL64]]
// ARM64-DAG: !DIGlobalVariable(name: "g_ull",{{.*}} type: ![[ULL64]]
// ARM64-DAG: !DILocalVariable(name: "l", arg: 3,{{.*}} type: ![[L64]])
