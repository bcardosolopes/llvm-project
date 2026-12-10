// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s -check-prefix=CIR
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s -check-prefix=LLVM
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s -check-prefix=OGCG

// A discarded temporary with a destructor, built in the right-hand side of
// `&&` or `||`, is destroyed at the end of the full expression, after the
// operator's cir.ternary, under a flag that the right-hand side sets. Its
// alloca must sit outside the cir.ternary so that it dominates the
// destructor call.

struct H {
  H();
  ~H();
};

bool andTemp(int k) { return k && (H(), true); }

// CIR-LABEL: cir.func {{.*}} @_Z7andTempi(
// CIR:         %[[FLAG:.*]] = cir.alloca !cir.bool, !cir.ptr<!cir.bool>, ["cleanup.cond"]
// CIR:         %[[TMP:.*]] = cir.alloca !rec_H, !cir.ptr<!rec_H>, ["agg.tmp.ensured"]
// CIR:         cir.ternary({{.*}}, true {
// CIR:           cir.call @_ZN1HC1Ev(%[[TMP]])
// CIR:           cir.store {{.*}}, %[[FLAG]]
// CIR:         }, false {
// CIR:         })
// CIR:         %[[ACTIVE:.*]] = cir.load {{.*}} %[[FLAG]]
// CIR:         cir.if %[[ACTIVE]] {
// CIR:           cir.call @_ZN1HD1Ev(%[[TMP]])

// LLVM-LABEL: define dso_local {{.*}} @_Z7andTempi(
// LLVM:         call void @_ZN1HC1Ev(ptr {{.*}} %[[TMP:.*]])
// LLVM:         call void @_ZN1HD1Ev(ptr {{.*}} %[[TMP]])

// OGCG-LABEL: define dso_local {{.*}} @_Z7andTempi(
// OGCG:         call void @_ZN1HC1Ev(ptr {{.*}} %[[TMP:.*]])
// OGCG:         call void @_ZN1HD1Ev(ptr {{.*}} %[[TMP]])

bool orTemp(int k) { return k || (H(), false); }

// CIR-LABEL: cir.func {{.*}} @_Z6orTempi(
// CIR:         %[[TMP:.*]] = cir.alloca !rec_H, !cir.ptr<!rec_H>, ["agg.tmp.ensured"]
// CIR:         cir.ternary({{.*}}, true {
// CIR:         }, false {
// CIR:           cir.call @_ZN1HC1Ev(%[[TMP]])
// CIR:         })
// CIR:         cir.if
// CIR:           cir.call @_ZN1HD1Ev(%[[TMP]])

// The same temporary two levels of branch scopes deep.
bool nested(int k, int j) { return k && (j && (H(), true)); }

// CIR-LABEL: cir.func {{.*}} @_Z6nestedii(
// CIR:         %[[TMP:.*]] = cir.alloca !rec_H, !cir.ptr<!rec_H>, ["agg.tmp.ensured"]
// CIR:         cir.ternary(
// CIR:           cir.ternary(
// CIR:             cir.call @_ZN1HC1Ev(%[[TMP]])
// CIR:         cir.if
// CIR:           cir.call @_ZN1HD1Ev(%[[TMP]])

// A temporary without a destructor needs no cleanup, and its alloca stays in
// the right-hand side's scope.
struct U {
  U();
  int x;
};
bool trivialTemp(int k) { return k && (U(), true); }

// CIR-LABEL: cir.func {{.*}} @_Z11trivialTempi(
// CIR:         cir.ternary({{.*}}, true {
// CIR-NEXT:      cir.alloca !rec_U, !cir.ptr<!rec_U>, ["agg.tmp.ensured"]
