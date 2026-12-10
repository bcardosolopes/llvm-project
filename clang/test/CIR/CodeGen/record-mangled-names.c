// RUN: %clang_cc1 -triple aarch64-linux-android -fclangir -emit-cir \
// RUN:   -mllvm -cir-record-mangled-names %s -o - | FileCheck %s

// A C record's mangled name has scope `c`: units agree on it, but C lets two
// units define one tag differently. An unnamed type with no typedef name is
// local.

struct node {
  int v;
  struct node *next;
};
// CHECK-DAG: !cir.record<struct "node" mangled c "4node" {!s32i, !cir.ptr<!cir.record<struct "node">>}>
typedef struct {
  short s;
} ctd;
// CHECK-DAG: !cir.record<struct "ctd" mangled c "3ctd" {!s16i}>
static struct {
  int k;
} anon_c;
// CHECK-DAG: !cir.record<struct "anon.{{[0-9]+}}" mangled local "3$_0" {!s32i}>
union un {
  int i;
  float f;
};
// CHECK-DAG: !cir.record<union "un" mangled c "2un" {!s32i, !cir.float}>

int g(struct node *n, ctd t, union un *u) { return n->v + anon_c.k + t.s + u->i; }
