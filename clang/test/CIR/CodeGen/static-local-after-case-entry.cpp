// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -emit-llvm %s -o %t.og.ll
// RUN: FileCheck --input-file=%t.og.ll %s --check-prefix=LLVM

// The block after a `break`, a `return`, a noreturn call or a `goto` has no
// predecessor, but a later case, default or label in the same scope enters
// it. A static local declared there is initialized as in classic CodeGen;
// before, CIRGen took it as unreachable and emitted only its global: no
// guarded initialization, and a null pointer for the address of another
// static.

[[noreturn]] void die(unsigned);
unsigned initv(unsigned x);

// CIR-DAG: cir.global {{.*}} @_ZZ13constant_addrjE1s = #cir.global_view<@_ZZ13constant_addrjE1t> : !cir.ptr<!u32i>
// LLVM-DAG: @_ZZ13constant_addrjE1s = internal global ptr @_ZZ13constant_addrjE1t
// LLVM-DAG: @_ZZ13constant_addrjE1t = internal global i32 5

unsigned after_break(unsigned k) {
  unsigned r = 1;
  switch (k) {
  case 0: {
    r = 2;
    break;
  case 1:
    r += 1;
    static unsigned s = initv(4);
    r += s;
  }
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @_Z11after_breakj(
// CIR:         cir.case(equal, [#cir.int<1> : !u32i])
// CIR:         cir.call @__cxa_guard_acquire(
// CIR:         cir.call @_Z5initvj(
// CIR:       cir.return
// LLVM-LABEL: define {{.*}} @_Z11after_breakj(
// LLVM:         call i32 @__cxa_guard_acquire(ptr @_ZGVZ11after_breakjE1s)
// LLVM:         call {{.*}} i32 @_Z5initvj(i32 noundef 4)
// LLVM:       ret i32

unsigned after_label(unsigned k) {
  unsigned r = 1;
  if (k)
    goto L;
  die(r);
L:
  static unsigned s = initv(5);
  r += s;
  return r;
}
// CIR-LABEL: cir.func {{.*}} @_Z11after_labelj(
// CIR:         cir.label "L"
// CIR:         cir.call @__cxa_guard_acquire(
// LLVM-LABEL: define {{.*}} @_Z11after_labelj(
// LLVM:         call i32 @__cxa_guard_acquire(ptr @_ZGVZ11after_labeljE1s)
// LLVM:         call {{.*}} i32 @_Z5initvj(i32 noundef 5)

unsigned after_return(unsigned k) {
  unsigned r = 1;
  switch (k) {
  case 0: {
    return 9;
  default:
    static unsigned s = initv(6);
    r += s;
  }
  }
  return r;
}
// LLVM-LABEL: define {{.*}} @_Z12after_returnj(
// LLVM:         call i32 @__cxa_guard_acquire(ptr @_ZGVZ12after_returnjE1s)

// A constant initializer that takes the address of another static.
unsigned constant_addr(unsigned k) {
  unsigned r = 1;
  switch (k) {
  case 0: {
    r = 2;
    break;
  case 1:
    static unsigned t = 5;
    static unsigned *s = &t;
    r += *s;
  }
  }
  return r;
}
