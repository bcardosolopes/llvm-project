// An op that may throw reaches the handlers of the try around it, so an object
// a handler reads is live before every such op in the try body, and a copy
// from it there must stay a copy: if the call throws, the handler reads the
// source. That includes the copy of a by-value argument of the throwing call
// itself, a try body that ends in a break rather than a yield, and an outer
// handler reached by a rethrow from an inner one.

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-move-opt \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir \
// RUN:   -mmlir --mlir-print-ir-after=cir-move-opt %s -o /dev/null 2>&1 \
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

void mayThrow();

struct R {
  int *p = nullptr;
  R() = default;
  R(const R &o);
  R(R &&o);
};
R::R(const R &o) : p(o.p) {}
R::R(R &&o) : p(o.p) { o.p = nullptr; }

void mayThrowWith(int k, R r);
void retain(int *p);

void handler_reads_byvalue_source() {
  // CHECK-LABEL: cir.func {{.*}}@_Z28handler_reads_byvalue_sourcev(
  // CHECK:         cir.call @_ZN1RC{{[12]}}ERKS_(
  // CHECK-NOT:     cir.call @_ZN1RC{{[12]}}EOS_(
  // CHECK:         cir.return
  R r;
  try {
    mayThrowWith(1, r);
  } catch (...) {
    retain(r.p);
  }
}

int handler_reads_source_after_break(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z32handler_reads_source_after_breaki(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  int s = 0;
  for (int i = 0; i < n; ++i) {
    try {
      b = a;
      mayThrow();
      break;
    } catch (...) {
      s += a.v;
    }
  }
  return s + b.v;
}

int handler_reads_source() {
  // CHECK-LABEL: cir.func {{.*}}@_Z20handler_reads_sourcev(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  try {
    b = a;
    mayThrow();
  } catch (...) {
    return a.v;
  }
  return b.v;
}

int loop_break_in_try(int n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z17loop_break_in_tryi(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  try {
    for (int i = 0; i < n; ++i) {
      b = a;
      break;
    }
    mayThrow();
  } catch (...) {
    return -1;
  }
  return a.v + b.v;
}

int outer_handler_reads_source() {
  // CHECK-LABEL: cir.func {{.*}}@_Z26outer_handler_reads_sourcev(
  // CHECK:         cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:     cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return
  T a;
  T b;
  try {
    try {
      b = a;
      mayThrow();
    } catch (...) {
      throw;
    }
  } catch (...) {
    return a.v;
  }
  return b.v;
}
