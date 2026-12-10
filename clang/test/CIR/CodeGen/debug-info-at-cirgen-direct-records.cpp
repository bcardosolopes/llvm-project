// -fclangir-debug-info-at-cirgen on clang's own route: a function whose
// subprogram CIRGen recorded keeps the debug information classic CodeGen's
// builder gave it. The lowering's repairs of its own debug information from
// the AST skip such a function, as they do in cir-link, which has no AST; one
// of them, the signature-type repair, recursed without end over the recorded
// types of these self-referential records.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O2 -fclangir \
// RUN:     -fclangir-mem2reg -debug-info-kind=constructor -dwarf-version=5 \
// RUN:     -fclangir-debug-info-at-cirgen -emit-llvm -disable-llvm-passes \
// RUN:     %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O0 -fclangir \
// RUN:     -debug-info-kind=constructor -dwarf-version=5 \
// RUN:     -fclangir-debug-info-at-cirgen -emit-llvm %s -o - | FileCheck %s

struct Node {
  int value;
  Node *next;
};

struct Outer;
struct Inner {
  Outer *outer;
};
struct Outer {
  Inner *inner;
  int value;
};

int sum(Node *node) {
  int total = 0;
  for (; node; node = node->next)
    total += node->value;
  return total;
}

Outer *back(Inner *inner) { return inner->outer; }

// CHECK: define {{.*}}@_Z3sumP4Node({{.*}}!dbg ![[SUM:[0-9]+]]
// CHECK: define {{.*}}@_Z4backP5Inner({{.*}}!dbg ![[BACK:[0-9]+]]
// CHECK-DAG: ![[SUM]] = distinct !DISubprogram(name: "sum", linkageName: "_Z3sumP4Node"
// CHECK-DAG: ![[BACK]] = distinct !DISubprogram(name: "back", linkageName: "_Z4backP5Inner"
// CHECK-DAG: !DICompositeType(tag: DW_TAG_structure_type, name: "Node"
// CHECK-DAG: !DICompositeType(tag: DW_TAG_structure_type, name: "Outer"
