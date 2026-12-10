// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM

// A goto out of a statement expression leaves the full expression around it,
// so the temporaries that the full expression has built are destroyed first.
// A goto to a label inside the statement expression destroys nothing.

struct T { unsigned v; T(unsigned v); ~T(); };

unsigned leave_full_expression(unsigned p) {
  unsigned v0 = p;
  v0 = (T(57u).v ? 1u : 7u) + ({ goto O; 0u; });
O:
  return v0;
}
// CIR-LABEL: cir.func {{.*}} @_Z21leave_full_expressionj(
// CIR:         cir.call @_ZN1TC1Ej(
// CIR:         cir.scope {
// CIR-NEXT:      cir.call @_ZN1TD1Ev(
// CIR-NEXT:      cir.goto "O"
// LLVM-LABEL: define dso_local noundef i32 @_Z21leave_full_expressionj(
// LLVM:         call void @_ZN1TC1Ej(
// LLVM:         select i1
// LLVM-NEXT:    call void @_ZN1TD1Ev(
// LLVM-NEXT:    br label

unsigned stay_in_statement_expression(unsigned p) {
  unsigned v0 = T(5u).v + ({ if (p) goto I; p++; I: p; });
  return v0;
}
// CIR-LABEL: cir.func {{.*}} @_Z28stay_in_statement_expressionj(
// CIR:         cir.if
// CIR-NEXT:      cir.goto "I"
// CIR:         cir.label "I"

// A local label is declared before its statement. The statement, inside the
// statement expression, is where the label is: the goto stays in the full
// expression and destroys nothing.
unsigned local_label_in_statement_expression(unsigned p) {
  __label__ h;
  unsigned v = 0;
  v = T(1u).v + ({ if (p) goto h; h: 2u; });
  return v;
}
// CIR-LABEL: cir.func {{.*}} @_Z35local_label_in_statement_expressionj(
// CIR:         cir.if
// CIR-NEXT:      cir.goto "h{{.*}}"
// CIR:         cir.label "h{{.*}}"
