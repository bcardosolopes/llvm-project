// A tolerance drill enters each record pair once, cycles included.
//
// N0 .. N24 form one reference cycle (N24 points back at N0), and each
// record points at the next one twice. Leaf is incomplete in a.cpp and
// complete in b.cpp. Every record's digest takes its component's, so all 25
// differ between the inputs, and each reconcile drill descends the cycle.
// Every nested verdict there cuts at the record on the path. When cut
// verdicts did not memoize, a drill walked each of the 2^24 paths: it took
// the default 5,000,000-visit budget, tripped it and split all 25 records.
// Memoized, a drill enters each pair once, well inside a budget of 1,000,
// and only nested completeness differs, so the records unify.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir -fclangir-fat-objects \
// RUN: -O1 -c %t/a.cpp -o %t/a.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir -fclangir-fat-objects \
// RUN: -O1 -c %t/b.cpp -o %t/b.o
// RUN: cir-link %t/a.o %t/b.o -o %t/linked.cir \
// RUN: --tolerance-drill-budget=1000 > %t/linked.txt 2>&1
// RUN: FileCheck %s --check-prefix=DIAG --allow-empty < %t/linked.txt
// RUN: cir-opt %t/linked.cir | FileCheck %s
// DIAG-NOT: exceeded its visit budget
// CHECK-NOT: N{{[0-9]+}}.m{{[0-9]+}}
// CHECK: !rec_N0 = !cir.record<struct "N0"
// CHECK-NOT: N{{[0-9]+}}.m{{[0-9]+}}

//--- a.cpp
struct Leaf;
struct N0;
struct N1;
struct N2;
struct N3;
struct N4;
struct N5;
struct N6;
struct N7;
struct N8;
struct N9;
struct N10;
struct N11;
struct N12;
struct N13;
struct N14;
struct N15;
struct N16;
struct N17;
struct N18;
struct N19;
struct N20;
struct N21;
struct N22;
struct N23;
struct N24;
struct N24 { N0 *x; N0 *y; Leaf *leaf; };
struct N23 { N24 *x; N24 *y; };
struct N22 { N23 *x; N23 *y; };
struct N21 { N22 *x; N22 *y; };
struct N20 { N21 *x; N21 *y; };
struct N19 { N20 *x; N20 *y; };
struct N18 { N19 *x; N19 *y; };
struct N17 { N18 *x; N18 *y; };
struct N16 { N17 *x; N17 *y; };
struct N15 { N16 *x; N16 *y; };
struct N14 { N15 *x; N15 *y; };
struct N13 { N14 *x; N14 *y; };
struct N12 { N13 *x; N13 *y; };
struct N11 { N12 *x; N12 *y; };
struct N10 { N11 *x; N11 *y; };
struct N9 { N10 *x; N10 *y; };
struct N8 { N9 *x; N9 *y; };
struct N7 { N8 *x; N8 *y; };
struct N6 { N7 *x; N7 *y; };
struct N5 { N6 *x; N6 *y; };
struct N4 { N5 *x; N5 *y; };
struct N3 { N4 *x; N4 *y; };
struct N2 { N3 *x; N3 *y; };
struct N1 { N2 *x; N2 *y; };
struct N0 { N1 *x; N1 *y; };
int useA(N0 *n, N24 *t) { return (n->x == n->y) + (t->leaf != 0); }

//--- b.cpp
struct Leaf { int v; };
struct N0;
struct N1;
struct N2;
struct N3;
struct N4;
struct N5;
struct N6;
struct N7;
struct N8;
struct N9;
struct N10;
struct N11;
struct N12;
struct N13;
struct N14;
struct N15;
struct N16;
struct N17;
struct N18;
struct N19;
struct N20;
struct N21;
struct N22;
struct N23;
struct N24;
struct N24 { N0 *x; N0 *y; Leaf *leaf; };
struct N23 { N24 *x; N24 *y; };
struct N22 { N23 *x; N23 *y; };
struct N21 { N22 *x; N22 *y; };
struct N20 { N21 *x; N21 *y; };
struct N19 { N20 *x; N20 *y; };
struct N18 { N19 *x; N19 *y; };
struct N17 { N18 *x; N18 *y; };
struct N16 { N17 *x; N17 *y; };
struct N15 { N16 *x; N16 *y; };
struct N14 { N15 *x; N15 *y; };
struct N13 { N14 *x; N14 *y; };
struct N12 { N13 *x; N13 *y; };
struct N11 { N12 *x; N12 *y; };
struct N10 { N11 *x; N11 *y; };
struct N9 { N10 *x; N10 *y; };
struct N8 { N9 *x; N9 *y; };
struct N7 { N8 *x; N8 *y; };
struct N6 { N7 *x; N7 *y; };
struct N5 { N6 *x; N6 *y; };
struct N4 { N5 *x; N5 *y; };
struct N3 { N4 *x; N4 *y; };
struct N2 { N3 *x; N3 *y; };
struct N1 { N2 *x; N2 *y; };
struct N0 { N1 *x; N1 *y; };
int useB(N0 *n, N24 *t) { return (n->x == n->y) + t->leaf->v; }
