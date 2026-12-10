// A record whose anonymous member is the same in both inputs unifies when the
// rest of it differs only in nested completeness. The drill gave the
// anonymous member's "match, nothing excused" the named members' backstop,
// which splits: a named member is drilled only when its digest differs, so
// for it that verdict is an unexplained difference, but an anonymous member is
// drilled whatever its body, and for it the verdict says it is the same.
// cir-link split S into S and S.m1 with one body.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -O1 -c %t/a.cpp -o %t/a.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -O1 -c %t/b.cpp -o %t/b.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -O1 -c %t/c.cpp -o %t/c.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -O1 -c %t/d.cpp -o %t/d.o
//
// The same anonymous member, Inner incomplete in a.cpp: one S, in both orders,
// with --tolerance-drill-same-unnamed.
// RUN: cir-link %t/a.o %t/b.o -o %t/ab.cir --warn-odr-divergence \
// RUN:     --tolerance-drill-same-unnamed 2>&1 \
// RUN:   | FileCheck %s --check-prefix=DIAG --allow-empty
// RUN: cir-link %t/b.o %t/a.o -o %t/ba.cir --warn-odr-divergence \
// RUN:     --tolerance-drill-same-unnamed 2>&1 \
// RUN:   | FileCheck %s --check-prefix=DIAG --allow-empty
// RUN: cir-opt %t/ab.cir | FileCheck %s --check-prefix=ONE
// RUN: cir-opt %t/ba.cir | FileCheck %s --check-prefix=ONE
// DIAG-NOT: renamed to
// ONE-NOT: S.m1
// ONE: !rec_S = !cir.record<struct "S"
// ONE-NOT: S.m1
//
// Without it, the default, S still splits as it did before.
// RUN: cir-link %t/a.o %t/b.o -o %t/ab0.cir --warn-odr-divergence 2>&1 \
// RUN:   | FileCheck %s --check-prefix=SPLIT
//
// An anonymous member that differs (int against long) still splits S, as
// does a genuine difference beside an anonymous member that is the same.
// RUN: cir-link %t/a.o %t/c.o -o %t/ac.cir --warn-odr-divergence \
// RUN:     --tolerance-drill-same-unnamed 2>&1 \
// RUN:   | FileCheck %s --check-prefix=SPLIT
// RUN: cir-link %t/a.o %t/d.o -o %t/ad.cir --warn-odr-divergence \
// RUN:     --tolerance-drill-same-unnamed 2>&1 \
// RUN:   | FileCheck %s --check-prefix=SPLIT
// SPLIT: record 'S' has a different body than in an earlier input; renamed to 'S.m1'

//--- a.cpp
struct Inner;
struct S { Inner *p; struct { int x; } u; };
int useA(S *s) { return s->u.x; }

//--- b.cpp
struct Inner { int v; };
struct S { Inner *p; struct { int x; } u; };
int useB(S *s) { return s->u.x + s->p->v; }

//--- c.cpp
struct Inner { int v; };
struct S { Inner *p; struct { long x; } u; };
long useC(S *s) { return s->u.x + s->p->v; }

//--- d.cpp
struct Inner { int v; };
struct S { Inner *p; struct { int x; } u; long tail; };
long useD(S *s) { return s->u.x + s->p->v + s->tail; }
