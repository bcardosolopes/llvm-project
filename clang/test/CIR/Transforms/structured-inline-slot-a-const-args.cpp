// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   call-accounting=llvm optsize-threshold=10})' -o %t.default.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   call-accounting=llvm optsize-threshold=10 const-args=false})' \
// RUN:   -o %t.off.cir
// RUN: diff %t.default.cir %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir %s --check-prefixes=CHECK,OFF
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   call-accounting=llvm optsize-threshold=10 const-args=true})' \
// RUN:   -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir %s --check-prefixes=CHECK,ON
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg),cir-structured-inline{policy=slot-a \
// RUN:   call-accounting=llvm optsize-threshold=10 const-args=true}, \
// RUN:   cir.func(cir-structured-mem2reg),cir-structured-ipsccp{ \
// RUN:   erase-dead-tails=true evaluate-casts=true},cir.func(cir-peephole), \
// RUN:   cir.func(cir-generic-canonicalize),cir-symbol-dce)' \
// RUN:   | FileCheck %s --check-prefix=FOLDED

// `const-args` sizes a callee under the call's constant arguments, as
// LLVM's inline cost does: an op that folds to a constant, and the arm of a
// `cir.if` whose condition folds, are not counted. A call an inlined body
// brings that takes such a constant from the call site is considered again,
// by that rule only. Every caller here is `minsize` (-Oz).

using size_t = unsigned long;
void *operator new(size_t);
[[noreturn]] void throwLength();
void *alignedNew(size_t, size_t);
void bump();

// libc++'s `__libcpp_allocate`: the over-aligned arm returns from inside a
// `cir.if`, and is dead for an alignment of 8.
inline void *rawAllocate(size_t size, size_t align) {
  if (align > 16)
    return alignedNew(size, align);
  return operator new(size);
}

struct Node {
  long a[8];
};

// libc++'s `allocator<T>::allocate`: the length check is dead for n = 1.
struct Alloc {
  Node *allocate(size_t n) {
    if (n > ~size_t(0) / sizeof(Node))
      throwLength();
    return static_cast<Node *>(rawAllocate(n * sizeof(Node), alignof(Node)));
  }
};

struct Traits {
  static Node *allocate(Alloc &a, size_t n) { return a.allocate(n); }
};

// The traits layer is inlined either way. Its body brings `allocate(1)`,
// which `const-args` considers again and inlines; `rawAllocate` was
// inlined into `allocate` under its constant alignment.
// CHECK-LABEL: cir.func {{.*}}@_Z3oneR5Alloc(
// OFF: cir.call @_ZN5Alloc8allocateEm(
// ON-NOT: @_ZN5Alloc8allocateEm(
// ON: cir.call @_Znwm(
// CHECK: cir.return
// FOLDED-LABEL: cir.func {{.*}}@_Z3oneR5Alloc(
// FOLDED-NOT: cir.call @_Z11throwLengthv
// FOLDED-NOT: cir.call @_Z10alignedNewmm
// FOLDED: cir.call @_Znwm(
// FOLDED: cir.return
Node *one(Alloc &a) { return Traits::allocate(a, 1); }

// Without a constant, `allocate` stays a call.
// CHECK-LABEL: cir.func {{.*}}@_Z4someR5Allocm(
// CHECK: cir.call @_ZN5Alloc8allocateEm(
// CHECK: cir.return
Node *some(Alloc &a, size_t n) { return Traits::allocate(a, n); }

inline int ratio(int n, int d) {
  if (n / d > 3) {
    bump();
    bump();
    bump();
  }
  return n;
}

// 4 / 2 is not more than 3: the three calls are in a dead arm.
// CHECK-LABEL: cir.func {{.*}}@_Z5byTwov(
// OFF: cir.call @_Z5ratioii(
// ON-NOT: @_Z5ratioii(
// CHECK: cir.return
// FOLDED-LABEL: cir.func {{.*}}@_Z5byTwov(
// FOLDED-NOT: cir.call
// FOLDED: cir.return
int byTwo() { return ratio(4, 2); }

// A division by zero does not fold.
// CHECK-LABEL: cir.func {{.*}}@_Z6byZerov(
// CHECK: cir.call @_Z5ratioii(
// CHECK: cir.return
int byZero() { return ratio(4, 0); }
