// RUN: %clang_cc1 -triple aarch64-unknown-linux-android29 -O2 -fclangir -emit-cir %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android29 -Oz -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM
//
// cir-canonicalize puts every cir.scope on its worklist, and a scope whose
// operations at most read memory and whose results nothing uses is
// trivially dead. A volatile bit-field read declares a write of all memory
// (as volatile and ordered atomic accesses do), so a scope that holds one
// stays, as classic keeps the read: a loop body, nested braces, and a read
// in a loop without braces.

struct B {
  int b : 3;
  int c : 5;
};
volatile struct B vb;

// CHECK-LABEL: cir.func {{.*}}@loop_body(
// CHECK:         cir.get_bitfield {{.*}}is_volatile
// LLVM-LABEL: define {{.*}}@loop_body(
// LLVM:         load volatile
void loop_body(int n) {
  for (int i = 0; i < n; ++i) {
    (void)vb.c;
  }
}

// CHECK-LABEL: cir.func {{.*}}@loop_no_braces(
// CHECK:         cir.get_bitfield {{.*}}is_volatile
// LLVM-LABEL: define {{.*}}@loop_no_braces(
// LLVM:         load volatile
void loop_no_braces(int n) {
  for (int i = 0; i < n; ++i)
    (void)vb.c;
}

// CHECK-LABEL: cir.func {{.*}}@while_body(
// CHECK:         cir.get_bitfield {{.*}}is_volatile
// LLVM-LABEL: define {{.*}}@while_body(
// LLVM:         load volatile
void while_body(int n) {
  while (n--) {
    (void)vb.b;
  }
}

// CHECK-LABEL: cir.func {{.*}}@nested_braces(
// CHECK:         cir.get_bitfield {{.*}}is_volatile
// LLVM-LABEL: define {{.*}}@nested_braces(
// LLVM:         load volatile
void nested_braces(void) {
  {
    { (void)vb.b; }
  }
}
