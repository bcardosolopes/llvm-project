// RUN: %clang -target aarch64-none-linux-android21 -std=c++17 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -c %s -o %t.off.o
// RUN: %clang -target aarch64-none-linux-android21 -std=c++17 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -mllvm -cir-record-mangled-names \
// RUN:   -c %s -o %t.on.o
// RUN: llvm-objcopy --dump-section=.cir=%t.off.cir %t.off.o /dev/null
// RUN: llvm-objcopy --dump-section=.cir=%t.on.cir %t.on.o /dev/null
// RUN: cir-opt %t.off.cir | FileCheck %s --check-prefix=OFF
// RUN: cir-opt %t.on.cir | FileCheck %s
// RUN: llvm-objcopy --remove-section=.cir %t.off.o %t.off.code.o
// RUN: llvm-objcopy --remove-section=.cir %t.on.o %t.on.code.o
// RUN: cmp %t.off.code.o %t.on.code.o

// A fat object's ClangIR keeps the records' mangled names, for cir-link and
// the whole-app stage. Everything else in the object, the native code and
// the fat bitcode included, is the same with and without them.

// OFF-NOT: cir.record<{{.*}} mangled
// CHECK-DAG: !cir.record<struct "ns::Node" mangled "N2ns4NodeE" {!s32i, !cir.ptr<!cir.record<struct "ns::Node">>}>
// CHECK-DAG: !cir.record<struct "(anonymous namespace)::Local" mangled local "N12_GLOBAL__N_15LocalE" {!s64i}>

namespace ns {
struct Node {
  int v;
  Node *next;
};
} // namespace ns
namespace {
struct Local {
  long x;
};
Local g{3};
} // namespace

int sum(ns::Node *n) {
  int s = static_cast<int>(g.x);
  for (; n; n = n->next)
    s += n->v;
  return s;
}
