// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions -fexceptions -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions -fexceptions -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions -fexceptions -emit-llvm %s -o %t.og.ll
// RUN: FileCheck --input-file=%t.og.ll %s --check-prefix=LLVM

// The block after a noreturn call, a throw or __builtin_unreachable has no
// predecessor, but a later case, default or label in the same scope enters
// it. An object declared after that entry is destroyed at the end of the
// scope, as in classic CodeGen; before, CIRGen took the block as dead and
// dropped the destructor call.

[[noreturn]] void die(unsigned);
struct D {
  unsigned v;
  D(unsigned x);
  ~D();
};

unsigned after_call(unsigned k) {
  unsigned r = 7;
  switch (k) {
  case 0: {
    die(r);
  case 1:
    D d(5);
    r += d.v;
  }
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @_Z10after_callj(
// CIR:         cir.call @_Z3diej(
// CIR-NEXT:    cir.unreachable
// CIR:         cir.case(equal, [#cir.int<1> : !u32i])
// CIR:         cir.call @_ZN1DD1Ev(
// CIR:       cir.return
// LLVM-LABEL: define {{.*}} @_Z10after_callj(
// LLVM:         call void @_ZN1DD1Ev(
// LLVM:       ret i32

unsigned after_default(unsigned k) {
  unsigned r = 7;
  switch (k) {
  case 0: {
    die(r);
  default:
    D d(5);
    r += d.v;
  }
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @_Z13after_defaultj(
// CIR:         cir.case(default, [])
// CIR:         cir.call @_ZN1DD1Ev(
// LLVM-LABEL: define {{.*}} @_Z13after_defaultj(
// LLVM:         call void @_ZN1DD1Ev(

unsigned after_label(unsigned k) {
  unsigned r = 7;
  if (k)
    goto L;
  {
    die(r);
  L:
    D d(5);
    r += d.v;
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @_Z11after_labelj(
// CIR:         cir.label "L"
// CIR:         cir.call @_ZN1DD1Ev(
// LLVM-LABEL: define {{.*}} @_Z11after_labelj(
// LLVM:         call void @_ZN1DD1Ev(

unsigned after_throw(unsigned k) {
  unsigned r = 7;
  switch (k) {
  case 0: {
    throw 1;
  case 1:
    D d(5);
    r += d.v;
  }
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @_Z11after_throwj(
// CIR:         cir.throw
// CIR:         cir.call @_ZN1DD1Ev(
// LLVM-LABEL: define {{.*}} @_Z11after_throwj(
// LLVM:         call void @_ZN1DD1Ev(

unsigned after_unreachable(unsigned k) {
  unsigned r = 7;
  switch (k) {
  case 0: {
    __builtin_unreachable();
  case 1:
    D d(5);
    r += d.v;
  }
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @_Z17after_unreachablej(
// CIR:         cir.unreachable
// CIR:         cir.call @_ZN1DD1Ev(
// LLVM-LABEL: define {{.*}} @_Z17after_unreachablej(
// LLVM:         call void @_ZN1DD1Ev(

// The case is nested in an if; the object follows it in the same scope.
unsigned nested_case(unsigned k, bool c) {
  unsigned r = 7;
  switch (k) {
  case 0: {
    die(r);
    if (c) {
    case 1:
      r += 1;
    }
    D d(5);
    r += d.v;
  }
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @_Z11nested_casejb(
// CIR:         cir.call @_ZN1DD1Ev(
// LLVM-LABEL: define {{.*}} @_Z11nested_casejb(
// LLVM:         call void @_ZN1DD1Ev(

// A case of a switch inside the dead block does not enter it: nothing after
// the inner switch runs, and no destructor is emitted for it.
unsigned inner_switch(unsigned k) {
  unsigned r = 7;
  {
    die(r);
    switch (k) {
    case 1:
      r += 1;
    }
    D d(5);
    r += d.v;
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @_Z12inner_switchj(
// CIR-NOT:     cir.call @_ZN1DC1Ej(
// CIR:       cir.return
