// Audit hypothesis A: cir-move-opt has no const-source check, so a copy whose
// source is a `const` object is rewritten into a move — and the move special
// member then writes through a const object. Undefined behaviour, and a hard
// fault whenever the object lives in read-only storage.
//
// Gated in phase 2: isApplicable() rejects a copy whose source is rooted at a
// const alloca, or which the points-to analysis attributes to one, reporting
// MoCopyConstSource. The call below must stay on the copy assignment.
//
// Note the shape: the special members are defined out of line so both are
// emitted in this TU (cir-move-opt resolves the move against the functions
// present in the module), and the objects are default-constructed with NSDMIs
// because a call to any user-provided member marks the source as escaped.

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-move-opt \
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
  o.v = -1; // the move mutates the source
  return *this;
}

int const_source() {
  // CHECK-LABEL:   cir.func {{.*}}@_Z12const_sourcev()
  // CHECK:           cir.call @_ZN1TaSERKS_(
  // CHECK-NOT:       cir.call @_ZN1TaSEOS_(
  // CHECK:         cir.return

  const T a;
  T b;
  b.v = 0;
  b = a; // `a` is const and dead afterwards
  return b.v;
}
