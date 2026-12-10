// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -emit-llvm %s -o %t.og.ll
// RUN: FileCheck --input-file=%t.og.ll %s

// A `return` in a block that has no predecessor at CIRGen time, because a
// goto label after a noreturn call enters it, still runs the cleanups of the
// function scope: `CIRGenFunction::returnBlock` picks the jump depth from the
// block's predecessors, and the label's block has none until the gotos are
// resolved.

[[noreturn]] void die(unsigned);
struct D {
  unsigned v;
  D(unsigned x);
  ~D();
};

unsigned return_after_label(unsigned k) {
  unsigned r = 7;
  if (k)
    goto L;
  die(r);
L:
  D d(5);
  return r + d.v;
}
// CHECK-LABEL: define {{.*}} @_Z18return_after_labelj(
// CHECK:         call void @_ZN1DC1Ej(
// CHECK:         call void @_ZN1DD1Ev(
// CHECK:       ret i32
