// cir-move-opt under three opt-in precision options, each off by default:
//
//   -cir-pta-model-memset            the points-to analysis does not treat
//                                    `cir.libc.memset` as capturing its
//                                    destination
//   -cir-pta-dtor-this-no-escape     a destructor call does not capture `this`
//   -cir-move-opt-own-dtor-ends-life the copied-from object's own destructor
//                                    is not a use for the last-use test
//
// With -ftrivial-auto-var-init=zero every local starts with a memset, and
// without the first option that alone marks it escaped, so the pass reaches
// nothing at all. Without the other two, any local with a destructor is
// escaped and live up to its destructor (see move-opt-escape-limits.cpp).

// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -fclangir \
// RUN:   -fclangir-move-opt -mllvm -cir-move-opt-require-equivalence=false -ftrivial-auto-var-init=zero -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,OFF
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -fclangir \
// RUN:   -fclangir-move-opt -mllvm -cir-move-opt-require-equivalence=false -ftrivial-auto-var-init=zero \
// RUN:   -mllvm -cir-pta-model-memset -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,MEMSET
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -fclangir \
// RUN:   -fclangir-move-opt -mllvm -cir-move-opt-require-equivalence=false -ftrivial-auto-var-init=zero \
// RUN:   -mllvm -cir-pta-model-memset -mllvm -cir-pta-dtor-this-no-escape \
// RUN:   -mllvm -cir-move-opt-own-dtor-ends-life -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ALL
//
// Without automatic variable initialization the memset option has nothing to
// do: the default configuration already rewrites `plain`, and the options
// change only what they widen.
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -fclangir \
// RUN:   -fclangir-move-opt -mllvm -cir-move-opt-require-equivalence=false -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,NOINIT
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -fclangir \
// RUN:   -fclangir-move-opt -mllvm -cir-move-opt-require-equivalence=false -mllvm -cir-pta-model-memset \
// RUN:   -mllvm -cir-pta-dtor-this-no-escape \
// RUN:   -mllvm -cir-move-opt-own-dtor-ends-life -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ALL

struct Plain {
  int *p;
  Plain() {}
  // Defined: a copy or move with no body here could keep its source's
  // address, and the source would escape.
  Plain(const Plain &o) : p(o.p) {}
  Plain(Plain &&o) : p(o.p) { o.p = nullptr; }
};

struct Owner {
  int *p;
  Owner() {}
  Owner(const Owner &o) : p(o.p) {}
  Owner(Owner &&o) : p(o.p) { o.p = nullptr; }
  ~Owner();
};

void sinkPlain(Plain);
void sinkOwner(Owner);
void remember(Owner *);
void touch(Owner &);

// The pass rewrites only to a move constructor the module declares.
void use_moves(Plain &&p, Owner &&o) {
  sinkPlain(static_cast<Plain &&>(p));
  sinkOwner(static_cast<Owner &&>(o));
}

// No destructor: only the initialization memset stands in the way.
// CHECK-LABEL: cir.func{{.*}} @_Z5plainv()
// OFF: cir.call @_ZN5PlainC1ERKS_(
// MEMSET: cir.call @_ZN5PlainC1EOS_(
// ALL: cir.call @_ZN5PlainC1EOS_(
// NOINIT: cir.call @_ZN5PlainC1EOS_(
void plain() {
  Plain a;
  sinkPlain(a);
}

// A destructor: the copy becomes a move only with all three options. The
// destructor then runs on the moved-from object, as it does after std::move.
// CHECK-LABEL: cir.func{{.*}} @_Z5ownerv()
// OFF: cir.call @_ZN5OwnerC1ERKS_(
// MEMSET: cir.call @_ZN5OwnerC1ERKS_(
// ALL: cir.call @_ZN5OwnerC1EOS_(
// NOINIT: cir.call @_ZN5OwnerC1ERKS_(
// CHECK: cir.call @_ZN5OwnerD1Ev(
void owner() {
  Owner a;
  sinkOwner(a);
}

// Two copies: only the second is the last use.
// CHECK-LABEL: cir.func{{.*}} @_Z5twicev()
// ALL: cir.call @_ZN5OwnerC1ERKS_(
// ALL: cir.call @_ZN5OwnerC1EOS_(
// OFF-NOT: @_ZN5OwnerC1EOS_
void twice() {
  Owner a;
  sinkOwner(a);
  sinkOwner(a);
}

// A use after the copy keeps the copy.
// CHECK-LABEL: cir.func{{.*}} @_Z13used_after_itv()
// CHECK-NOT: @_ZN5OwnerC1EOS_
// CHECK: cir.call @_ZN5OwnerC1ERKS_(
// CHECK-NOT: @_ZN5OwnerC1EOS_
// CHECK: cir.call @_Z5touchR5Owner(
void used_after_it() {
  Owner a;
  sinkOwner(a);
  touch(a);
}

// An address captured before the copy is still an escape: code after the
// copy could read the object through it.
// CHECK-LABEL: cir.func{{.*}} @_Z8capturedv()
// CHECK-NOT: @_ZN5OwnerC1EOS_
// CHECK: cir.call @_ZN5OwnerC1ERKS_(
void captured() {
  Owner a;
  remember(&a);
  sinkOwner(a);
}
