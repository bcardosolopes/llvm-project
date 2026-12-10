// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-cir -O1 %s -o %t.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-sroa,cir-structured-mem2reg))' -o - | FileCheck %s
//
// cir-sroa on the ClangIR that CIRGen makes, then cir-structured-mem2reg:
// records and arrays whose members the function names at constant indices
// become SSA values.

int g(int);
struct P { int x; int y; };
struct Q { P a; long b; };
void use(P *);

// CHECK-LABEL: cir.func{{.*}} @_Z7membersi(
// CHECK-NOT:     cir.alloca
// CHECK:         %[[X:.*]] = cir.call @_Z1gi(%arg0)
// CHECK:         %[[Y:.*]] = cir.call @_Z1gi(
// CHECK:         %[[S:.*]] = cir.binop(add, %[[X]], %[[Y]])
// CHECK:         cir.return %[[S]]
int members(int k) {
  P p;
  p.x = g(k);
  p.y = g(k + 1);
  return p.x + p.y;
}

// The copy `q = p` becomes a copy of each member.
// CHECK-LABEL: cir.func{{.*}} @_Z6copiedi(
// CHECK-NOT:     cir.alloca
// CHECK:         %[[X:.*]] = cir.call @_Z1gi(%arg0)
// CHECK:         cir.binop(mul, %[[X]], %arg0)
int copied(int k) {
  P p{g(k), k};
  P q = p;
  return q.x * q.y;
}

// CHECK-LABEL: cir.func{{.*}} @_Z6nestedi(
// CHECK-NOT:     cir.alloca
int nested(int k) {
  Q q;
  q.a.x = k;
  q.a.y = g(k);
  q.b = 3;
  return q.a.x + q.a.y + (int)q.b;
}

// `= {}` is a memset of the record to zero.
// CHECK-LABEL: cir.func{{.*}} @_Z6zeroedi(
// CHECK-NOT:     cir.alloca
// CHECK-NOT:     cir.libc.memset
// CHECK:         cir.return
int zeroed(int k) {
  P p = {};
  p.y = k;
  return p.x + p.y;
}

// CHECK-LABEL: cir.func{{.*}} @_Z5arrayi(
// CHECK-NOT:     cir.alloca
int array(int k) {
  int a[2];
  a[0] = g(k);
  a[1] = k;
  return a[0] - a[1];
}

// A record returned by value is loaded whole, so it stays in memory.
// CHECK-LABEL: cir.func{{.*}} @_Z5byvali(
// CHECK:         cir.alloca !rec_P, !cir.ptr<!rec_P>, ["__retval"
P byval(int k) {
  P p;
  p.x = k;
  p.y = k;
  return p;
}

// A record whose address escapes stays in memory.
// CHECK-LABEL: cir.func{{.*}} @_Z7escapesi(
// CHECK:         cir.alloca !rec_P, !cir.ptr<!rec_P>, ["p"]
int escapes(int k) {
  P p;
  p.x = k;
  use(&p);
  return p.y;
}

// A member assigned to itself: after the split, the copy goes from the
// member's slot to the same slot, so it goes.
// CHECK-LABEL: cir.func{{.*}} @_Z8selfCopyi(
// CHECK-NOT:     cir.alloca
// CHECK-NOT:     cir.copy
// CHECK:         cir.return %arg0
struct In { long a; char b; };
struct Out { In m; int k; int e[3]; };
int selfCopy(int k) {
  Out o{};
  o.k = k;
  o.m = o.m;
  o.e[1] = o.e[1];
  return o.k;
}
