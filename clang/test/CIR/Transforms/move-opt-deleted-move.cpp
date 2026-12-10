// Audit hypothesis D, refuted — kept as a pinning test.
//
// getMoveAssignmentOperator()/getMoveConstructor() (ASTAttrInterfaces.td) return
// the first method satisfying isMove*() with no isDeleted() filter, so a deleted
// move special member can be selected. What saves us is accidental: a deleted
// function is never emitted, so the module symbol-table lookup in
// getMoveFuncFor misses and the candidate is rejected as "no move
// constructor/assignment available".
//
// Because the safety net is accidental, this test pins it: any change to how
// getMoveFuncFor resolves the move (in particular the planned pass split) must
// keep a deleted move from being selected.

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-move-opt \
// RUN:   -emit-cir -clangir-verify-diagnostics %s -o /dev/null
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-move-opt \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-move-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s

struct D {
  int v = 0;
  D() = default;
  D &operator=(const D &o);
  D &operator=(D &&) = delete;
};
D &D::operator=(const D &o) {
  v = o.v;
  return *this;
}

int deleted_move() {
  // CHECK-LABEL:   cir.func {{.*}}@_Z12deleted_movev()
  // CHECK:           cir.call @_ZN1DaSERKS_(
  // CHECK:         cir.return

  D a, b;
  a.v = 9;
  // expected-remark@+1 {{[CIR-PASS-MISSED:cir-move-opt] no move constructor/assignment available for the copied type}}
  b = a;
  return b.v;
}
