// cir-move-opt rewrites a copy into a move when LiveObjectAnalysis reports the
// source dead after it. `cir.break` and `cir.continue` are not region branch
// terminators, so the analysis used to find no successor for them: an object
// read only past a break (after the loop or switch) or past a continue (in the
// next iteration) looked dead at the copy, and the later read saw a moved-from
// object. Every copy below must stay a copy, for copy assignments (`T`) and
// copy constructions (`U`, including the copy of a by-value argument); the
// `_dead_source` functions are positive controls, where the source really is
// dead after the break.
//
// The special members are defined out of line so cir-move-opt finds the move
// in this TU, and the objects use NSDMIs because a call to a user-provided
// member would make the source escape.

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-move-opt \
// RUN:   -mllvm -cir-move-opt-require-equivalence=false \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-move-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s

struct T {
  int v = 42;
  T() = default;
  T &operator=(const T &o);
  T &operator=(T &&o);
};
T &T::operator=(const T &o) {
  v = o.v;
  return *this;
}
T &T::operator=(T &&o) {
  v = o.v;
  o.v = -1;
  return *this;
}

int for_break(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z9for_breaki(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  for (int i = 0; i < n; ++i) {
    b = a;
    break;
  }
  return a.v + b.v;
}

int nested_if_break(int n, bool c) {
  // CHECK-LABEL: cir.func {{.*}}@_Z15nested_if_breakib(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  for (int i = 0; i < n; ++i) {
    if (c) {
      b = a;
      break;
    }
  }
  return a.v + b.v;
}

int switch_break(int k) {
  // CHECK-LABEL: cir.func {{.*}}@_Z12switch_breaki(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  switch (k) {
  case 0:
    b = a;
    break;
  default:
    break;
  }
  return a.v + b.v;
}

// A break in a switch nested in a loop leaves the switch, not the loop.
int break_leaves_switch(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z19break_leaves_switchi(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  int s = 0;
  for (int i = 0; i < n; ++i) {
    switch (i) {
    case 1:
      b = a;
      break;
    }
    s += a.v;
  }
  return s + b.v;
}

int while_continue(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z14while_continuei(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  int s = 0;
  while (n-- > 0) {
    s += a.v;
    b = a;
    continue;
  }
  return s + b.v;
}

int do_while_continue(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z17do_while_continuei(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  int s = 0;
  do {
    s += a.v;
    b = a;
    continue;
  } while (--n > 0);
  return s + b.v;
}

// A continue in a for loop resumes at the step.
int for_continue_step(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z17for_continue_stepi(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  int s = 0;
  for (int i = 0; i < n; s += a.v, ++i) {
    b = a;
    continue;
  }
  return s + b.v;
}

// A continue in a switch nested in a loop resumes the loop.
int continue_in_switch(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z18continue_in_switchi(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  int s = 0;
  for (int i = 0; i < n; ++i) {
    s += a.v;
    switch (i) {
    case 1:
      b = a;
      continue;
    }
  }
  return s + b.v;
}

int for_break_dead_source(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z21for_break_dead_sourcei(
  // CHECK-NOT:     cir.call @_ZN1TaSERKS_(
  // CHECK:         cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  for (int i = 0; i < n; ++i) {
    b = a;
    break;
  }
  return b.v;
}

struct U {
  int v = 7;
  U() = default;
  U(const U &o);
  U(U &&o);
};
U::U(const U &o) : v(o.v) {}
U::U(U &&o) : v(o.v) { o.v = -1; }

int take(U u);

int ctor_for_break(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z14ctor_for_breaki(
  // CHECK:         cir.call @_ZN1UC{{[12]}}ERKS_(
  // CHECK-NOT:     cir.call @_ZN1UC{{[12]}}EOS_(
  // CHECK:         cir.return
  U a;
  int s = 0;
  for (int i = 0; i < n; ++i) {
    U b(a);
    s += b.v;
    break;
  }
  return s + a.v;
}

int ctor_while_continue(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z19ctor_while_continuei(
  // CHECK:         cir.call @_ZN1UC{{[12]}}ERKS_(
  // CHECK-NOT:     cir.call @_ZN1UC{{[12]}}EOS_(
  // CHECK:         cir.return
  U a;
  int s = 0;
  while (n-- > 0) {
    s += a.v;
    U b(a);
    s += b.v;
    continue;
  }
  return s;
}

int byvalue_switch_break(int k) {
  // CHECK-LABEL: cir.func {{.*}}@_Z20byvalue_switch_breaki(
  // CHECK:         cir.call @_ZN1UC{{[12]}}ERKS_(
  // CHECK-NOT:     cir.call @_ZN1UC{{[12]}}EOS_(
  // CHECK:         cir.return
  U a;
  int s = 0;
  switch (k) {
  case 0:
    s += take(a);
    break;
  }
  return s + a.v;
}

int ctor_for_break_dead_source(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z26ctor_for_break_dead_sourcei(
  // CHECK-NOT:     cir.call @_ZN1UC{{[12]}}ERKS_(
  // CHECK:         cir.call @_ZN1UC{{[12]}}EOS_(
  // CHECK:         cir.return
  U a;
  int s = 0;
  for (int i = 0; i < n; ++i) {
    U b(a);
    s += b.v;
    break;
  }
  return s;
}
