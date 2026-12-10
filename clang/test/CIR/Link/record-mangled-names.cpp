// cir-link keeps the records' mangled names (-cir-record-mangled-names), and
// two inputs that give one C++ mangled name two bodies break the
// one-definition rule: a warning by default, an error with
// --odr-severity=record-mangled=error (`record-mangled`). Records with
// different mangled names are different types, whatever their CIR names and
// bodies, and never unify. C records and local ones may differ between
// inputs: they are renamed apart as before, keeping their mangled names.
//
// RUN: rm -rf %t && split-file %s %t && cd %t
// DEFINE: %{cc} = %clang --target=aarch64-unknown-linux-android -fclangir \
// DEFINE:   -fclangir-fat-objects -O1
// DEFINE: %{on} = -mllvm -cir-record-mangled-names
// RUN: %{cc} %{on} -c flat.cpp -o flat.cpp.o
// RUN: %{cc} %{on} -DTHREE_D=1 -c deep.cpp -o deep.cpp.o
// RUN: %{cc} -c flat.cpp -o flat.off.o
// RUN: %{cc} -DTHREE_D=1 -c deep.cpp -o deep.off.o
// RUN: %{cc} %{on} -c s1.cpp -o s1.cpp.o
// RUN: %{cc} %{on} -c s2.cpp -o s2.cpp.o
// RUN: %{cc} %{on} -c e1.cpp -o e1.cpp.o
// RUN: %{cc} %{on} -c e2.cpp -o e2.cpp.o
// RUN: %{cc} %{on} -c n1.c -o n1.c.o
// RUN: %{cc} %{on} -c n2.c -o n2.c.o
// RUN: %{cc} %{on} -c j.c -o j.c.o
// RUN: %{cc} %{on} -c j.cpp -o j.cpp.o
// RUN: %{cc} %{on} -c shared.c -o shared.c.o
// RUN: %{cc} %{on} -c shared.cpp -o shared.cpp.o
// RUN: %{cc} %{on} -c ph1.cpp -o ph1.cpp.o
// RUN: %{cc} %{on} -c ph2.cpp -o ph2.cpp.o
// RUN: %{cc} %{on} -c hid1.cpp -o hid1.cpp.o
// RUN: %{cc} %{on} -c hid2.cpp -o hid2.cpp.o
// RUN: %{cc} %{on} -c q1.cpp -o q1.cpp.o
// RUN: %{cc} %{on} -c q2.cpp -o q2.cpp.o

// One C++ name, two bodies: an error when asked for.
// RUN: not cir-link flat.cpp.o deep.cpp.o --odr-severity=record-mangled=error \
// RUN:   -o odr.cir 2>&1 | FileCheck %s --check-prefix=ODR
// ODR:      deep.cpp.o:0:0: error: record 'Point' (mangled name '5Point') has a body that differs from the one 'flat.cpp.o' gave it, which breaks the one-definition rule
// ODR-NEXT: deep.cpp.o:0:0: note: here: record packed=0 padded=0 { !cir.int<s, 32> !cir.float }
// ODR-NEXT: deep.cpp.o:0:0: note: there: record packed=0 padded=0 { !cir.int<s, 32> !cir.int<s, 32> }

// By default it is a warning: the link goes on, and the renamed copy keeps
// the name.
// RUN: cir-link flat.cpp.o deep.cpp.o -o warn.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=WARN
// WARN: deep.cpp.o:0:0: warning: record 'Point' (mangled name '5Point') has a body
// RUN: cir-opt warn.cir | FileCheck %s --check-prefix=WARN-OUT
// WARN-OUT-DAG: !cir.record<struct "Point" mangled "5Point" {!s32i, !s32i}>
// WARN-OUT-DAG: !cir.record<struct "Point.m1" mangled "5Point" {!s32i, !cir.float}>

// A function pointer member is not part of the check: a unit that sees the
// function's result incomplete types the pointer with a placeholder function
// type, and the class is the same.
// RUN: cir-link ph1.cpp.o ph2.cpp.o -o ph.cir

// Without mangled names, the same inputs only rename, as before.
// RUN: cir-link flat.off.o deep.off.o -o off.cir

// A public class with a member of an anonymous-namespace type: the member's
// local name is the same string in both units, so it is compared by its
// body, and a different body is reported.
// RUN: not cir-link hid1.cpp.o hid2.cpp.o --odr-severity=record-mangled=error \
// RUN:   -o hid.cir 2>&1 | FileCheck %s --check-prefix=HIDDEN
// HIDDEN: hid2.cpp.o:0:0: error: record 'Pub' (mangled name '3Pub') has a body that differs from the one 'hid1.cpp.o' gave it, which breaks the one-definition rule
// HIDDEN: note: here: record packed=0 padded=0 { local(000 !cir.double !cir.int<u, 8>) !cir.int<s, 32> }
// HIDDEN: note: there: record packed=0 padded=0 { local(000 !cir.int<s, 64>) !cir.int<s, 32> }

// A member of an unnamed type has a local name from a per-unit counter
// (`$_0` here, `$_1` where another unnamed type comes first): one body is no
// violation.
// RUN: cir-link q1.cpp.o q2.cpp.o --odr-severity=record-mangled=error \
// RUN:   -o q.cir

// One unit with mangled names and one without: a warning, once, since the
// records they share are not unified.
// RUN: cir-link flat.cpp.o flat.off.o -o mix.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=MIX --implicit-check-not=warning
// MIX: flat.off.o:0:0: warning: the inputs mix records with and without mangled names: 'flat.cpp.o' has them and 'flat.off.o' does not, so the records they share are not unified (-cir-record-mangled-names)

// Local classes `S` of inline function f() and a namespace-scope `S` print
// alike and have one body, but are different types: two records. Two
// anonymous-namespace classes `H` with different bodies are renamed apart
// without an error.
// RUN: cir-link s1.cpp.o s2.cpp.o -o s.cir
// RUN: cir-opt s.cir | FileCheck %s --check-prefix=LOCAL
// LOCAL-DAG: !cir.record<struct "S" mangled "Z1fvE1S" {!s32i}>
// LOCAL-DAG: !cir.record<struct "S.m{{[0-9]+}}" mangled "1S" {!s32i}>
// LOCAL-DAG: !cir.record<struct "(anonymous namespace)::H" mangled local "N12_GLOBAL__N_11HE" {!s32i}>
// LOCAL-DAG: !cir.record<struct "(anonymous namespace)::H.m{{[0-9]+}}" mangled local "N12_GLOBAL__N_11HE" {!s64i}>

// One class declared with two keywords is one record.
// RUN: cir-link e1.cpp.o e2.cpp.o -o e.cir
// RUN: cir-opt e.cir | FileCheck %s --check-prefix=KEYWORD
// KEYWORD:     !cir.record<struct "E" mangled "1E" {!s32i}>
// KEYWORD-NOT: !cir.record<{{.*}} mangled "1E"

// A C struct that a C and a C++ unit share is one record. Two C units with two
// bodies for `struct node`, and a C and a C++ unit with two bodies for
// `_JNIEnv`, are renamed, not errors.
// RUN: cir-link shared.c.o shared.cpp.o -o shared.cir
// RUN: cir-opt shared.cir | FileCheck %s --check-prefix=SHARED
// SHARED:     !cir.record<struct "cb" mangled c "2cb" {!cir.ptr<!cir.func<()>>}>
// SHARED-NOT: !cir.record<{{.*}} mangled {{(c )?}}"2cb"
// RUN: cir-link n1.c.o n2.c.o -o n.cir
// RUN: cir-opt n.cir | FileCheck %s --check-prefix=C
// C-DAG: !cir.record<struct "node" mangled c "4node" {!s32i}>
// C-DAG: !cir.record<struct "node.m{{[0-9]+}}" mangled c "4node" {!cir.float}>
// RUN: cir-link j.c.o j.cpp.o --odr-severity=record-renamed=warning \
// RUN:   -o j.cir 2>&1 | FileCheck %s --check-prefix=JNI
// JNI: j.cpp.o:0:0: warning: record '_JNIEnv' has a different body than in an earlier input; renamed to '_JNIEnv.m{{[0-9]+}}'
// RUN: cir-opt j.cir | FileCheck %s --check-prefix=JNI-OUT
// JNI-OUT-DAG: !cir.record<struct "_JNIEnv" mangled c "7_JNIEnv" {!cir.ptr<!void>}>
// JNI-OUT-DAG: !cir.record<struct "_JNIEnv.m{{[0-9]+}}" mangled "7_JNIEnv" {!cir.ptr<!void>, !s32i}>

//--- point.h
struct Point {
  int x;
#if THREE_D
  float z;
#else
  int y;
#endif
};

//--- flat.cpp
#include "point.h"
int flat(Point *p) { return p->x; }

//--- deep.cpp
#include "point.h"
int deep(Point *p) { return p->x; }

//--- s1.cpp
inline int f() {
  struct S {
    int a;
  } s{1};
  return s.a;
}
int use1() { return f(); }
namespace {
struct H {
  int a;
};
} // namespace
int h1(H *h) { return h->a; }
void *k1 = (void *)&h1;

//--- s2.cpp
struct S {
  int a;
};
int use2(S *s) { return s->a; }
namespace {
struct H {
  long b;
};
} // namespace
long h2(H *h) { return h->b; }
void *k2 = (void *)&h2;

//--- e1.cpp
struct E;
int take(E *e);
int fwd(E *e) { return take(e); }
class E {
public:
  int a;
};
int take(E *e) { return e->a; }

//--- e2.cpp
struct E {
  int a;
};
int other(E *e) { return e->a + 1; }

//--- n1.c
struct node {
  int v;
};
int n1(struct node *n) { return n->v; }

//--- n2.c
struct node {
  float w;
};
float n2(struct node *n) { return n->w; }

//--- j.c
struct _JNIEnv {
  const void *functions;
};
int jc(struct _JNIEnv *e) { return e->functions != 0; }

//--- j.cpp
struct _JNIEnv {
  const void *functions;
  int extra;
};
int jcpp(_JNIEnv *e) { return e->extra; }

//--- cb.h
#ifdef __cplusplus
extern "C" {
#endif
struct cb {
  void (*fn)(void);
};
int run(struct cb *c);
#ifdef __cplusplus
}
#endif

//--- shared.c
#include "cb.h"
int run(struct cb *c) {
  c->fn();
  return 0;
}

//--- shared.cpp
#include "cb.h"
static void f() {}
int go() {
  cb c{&f};
  return run(&c);
}

//--- ph1.cpp
struct Big;
struct Inv {
  Big (*call)(int);
};
Inv g1;

//--- ph2.cpp
struct Big {
  int a;
};
struct Inv {
  Big (*call)(int);
};
Inv g2;

//--- hid.h
namespace {
struct Hidden {
  HIDDEN_BODY
};
} // namespace
struct Pub {
  Hidden h;
  int k;
};

//--- hid1.cpp
#define HIDDEN_BODY long a;
#include "hid.h"
int f1(Pub *p) { return p->k; }

//--- hid2.cpp
#define HIDDEN_BODY double a; char b;
#include "hid.h"
int f2(Pub *p) { return p->k; }

//--- q.h
static struct {
  long a;
} uv;
struct Q {
  decltype(uv) m;
  int k;
};

//--- q1.cpp
#include "q.h"
int q1(Q *q) { return q->k; }

//--- q2.cpp
static struct {
  int z;
} other;
#include "q.h"
int q2(Q *q) { return q->k + other.z; }
