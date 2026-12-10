// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -fclangir \
// RUN:   -emit-llvm -debug-info-kind=limited -Wno-strict-prototypes %s \
// RUN:   -o %t.arm.cir.ll
// RUN: FileCheck --input-file=%t.arm.cir.ll %s
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi \
// RUN:   -emit-llvm -debug-info-kind=limited -Wno-strict-prototypes %s \
// RUN:   -o %t.arm.ogcg.ll
// RUN: FileCheck --input-file=%t.arm.ogcg.ll %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -fclangir \
// RUN:   -emit-llvm -debug-info-kind=limited -Wno-strict-prototypes %s \
// RUN:   -o %t.arm64.cir.ll
// RUN: FileCheck --input-file=%t.arm64.cir.ll %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android \
// RUN:   -emit-llvm -debug-info-kind=limited -Wno-strict-prototypes %s \
// RUN:   -o %t.arm64.ogcg.ll
// RUN: FileCheck --input-file=%t.arm64.ogcg.ll %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-android -fclangir \
// RUN:   -emit-llvm -debug-info-kind=limited -Wno-strict-prototypes %s \
// RUN:   -o %t.x64.cir.ll
// RUN: FileCheck --input-file=%t.x64.cir.ll %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-android \
// RUN:   -emit-llvm -debug-info-kind=limited -Wno-strict-prototypes %s \
// RUN:   -o %t.x64.ogcg.ll
// RUN: FileCheck --input-file=%t.x64.ogcg.ll %s

// A transparent union parameter is passed as its first member, so the
// signature that the lowering gives has that member's type. The repair of
// the debug types after translation describes the parameter, in its
// variable and in the signature, with the union's typedef, as classic
// CodeGen does, also for a K&R definition and a redeclaration.

typedef union {
  int i;
  float f;
} TU __attribute__((transparent_union));

void knrStyle(int i);
void knrStyle(tu) TU tu; {}

void declFirst(int i);
void declFirst(TU tu) {}

// CHECK-DAG: ![[TU:[0-9]+]] = !DIDerivedType(tag: DW_TAG_typedef, name: "TU",{{.*}} baseType: ![[U:[0-9]+]])
// CHECK-DAG: ![[U]] = distinct !DICompositeType(tag: DW_TAG_union_type,
// CHECK-DAG: ![[KNR:[0-9]+]] = distinct !DISubprogram(name: "knrStyle",{{.*}} type: ![[KNRT:[0-9]+]]
// CHECK-DAG: ![[KNRT]] = !DISubroutineType({{.*}}types: ![[KNRTS:[0-9]+]])
// CHECK-DAG: ![[KNRTS]] = !{null, ![[TU]]}
// CHECK-DAG: !DILocalVariable(name: "tu", arg: 1, scope: ![[KNR]],{{.*}} type: ![[TU]])
// CHECK-DAG: ![[DF:[0-9]+]] = distinct !DISubprogram(name: "declFirst",{{.*}} type: ![[KNRT]]
// CHECK-DAG: !DILocalVariable(name: "tu", arg: 1, scope: ![[DF]],{{.*}} type: ![[TU]])
