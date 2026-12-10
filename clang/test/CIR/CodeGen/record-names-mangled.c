// RUN: %clang_cc1 -triple aarch64-linux-android -fclangir -emit-cir \
// RUN:   -mllvm -cir-record-names-mangled %s -o - | FileCheck %s

// A C record is named by its mangled name too, with scope `c`.

struct node {
  struct node *next;
  int v;
};
int sum(struct node *n) { return n->v + n->next->v; }

// CHECK: !cir.record<struct "4node" mangled c {!cir.ptr<!cir.record<struct "4node">>, !s32i}>
