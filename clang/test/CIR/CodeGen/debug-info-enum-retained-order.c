// RUN: %clang_cc1 -fclangir -mllvm -clangir-debug-info-from-allocas -triple x86_64-unknown-linux -emit-llvm -debug-info-kind=limited -o - %s | FileCheck %s
// RUN: %clang_cc1 -fclangir -triple x86_64-unknown-linux -emit-llvm -debug-info-kind=limited -o - %s | FileCheck %s --check-prefix=DEFAULT

// Enum types retained for their referenced constants are listed in the
// order the function first refers to them, not by their declarations'
// addresses (which made the compile unit depend on the heap's layout). That
// is the order of the lowering with -clangir-debug-info-from-allocas.
// Without it, CIRGen describes the debug information with classic CodeGen's
// builder, which lists the enums in the compile unit by declaration order.

typedef union {
  enum { A0 = 0, A1 } a;
  enum { B0 = 0, B1 } b;
  enum { C0 = 0, C1 } c;
  enum { D0 = 0, D1 } d;
} U;

int f(int x) {
  return x * D1 + (x + 1) * B1 + (x + 2) * C1 + (x + 3) * A1;
}

// CHECK: !DICompileUnit({{.*}}retainedTypes: ![[RETAINED:[0-9]+]]
// CHECK: ![[RETAINED]] = !{![[D:[0-9]+]], ![[B:[0-9]+]], ![[C:[0-9]+]], ![[A:[0-9]+]]}
// CHECK-DAG: ![[D]] = !DICompositeType(tag: DW_TAG_enumeration_type, {{.*}}line: 15,
// CHECK-DAG: ![[B]] = !DICompositeType(tag: DW_TAG_enumeration_type, {{.*}}line: 13,
// CHECK-DAG: ![[C]] = !DICompositeType(tag: DW_TAG_enumeration_type, {{.*}}line: 14,
// CHECK-DAG: ![[A]] = !DICompositeType(tag: DW_TAG_enumeration_type, {{.*}}line: 12,

// DEFAULT: !DICompileUnit({{.*}}enums: ![[ENUMS:[0-9]+]]
// DEFAULT: ![[ENUMS]] = !{![[DA:[0-9]+]], ![[DB:[0-9]+]], ![[DC:[0-9]+]], ![[DD:[0-9]+]]}
// DEFAULT-DAG: ![[DA]] = !DICompositeType(tag: DW_TAG_enumeration_type, {{.*}}line: 12,
// DEFAULT-DAG: ![[DB]] = !DICompositeType(tag: DW_TAG_enumeration_type, {{.*}}line: 13,
// DEFAULT-DAG: ![[DC]] = !DICompositeType(tag: DW_TAG_enumeration_type, {{.*}}line: 14,
// DEFAULT-DAG: ![[DD]] = !DICompositeType(tag: DW_TAG_enumeration_type, {{.*}}line: 15,
