// dead-moved-from-dtor's moved-from proof counts a zero store in a move
// constructor as unconditional only if no operation before it can return
// first, and it never names a member of a union. It used to count a store in
// the entry block even after an `if` that returns, and a zero store to one
// union member even when a later store to another member overwrote it. Both
// made the pass erase a destructor that still had a resource to free.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -emit-cir %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -emit-cir %s -o - | FileCheck %s

struct Res {
  ~Res();
};
void note();

// When the source has `keep` set, the move constructor returns before it
// zeroes `o.p`, and the moved-from object still owns `p`.
struct EarlyReturn {
  Res *p = nullptr;
  bool keep = false;
  EarlyReturn() {}
  EarlyReturn(EarlyReturn &&o) : p(o.p) {
    if (o.keep)
      return;
    o.p = nullptr;
  }
  ~EarlyReturn() {
    if (p)
      delete p;
  }
};
void sinkEarlyReturn(EarlyReturn);

// CHECK-LABEL: cir.func{{.*}} @_Z12early_returnv()
// CHECK: cir.call @_ZN11EarlyReturnD1Ev(%0)
// CHECK: cir.return
void early_return() {
  EarlyReturn a;
  sinkEarlyReturn(static_cast<EarlyReturn &&>(a));
}

// A return after the zero store does not skip it, so the destructor is erased.
struct ReturnAfterZero {
  Res *p = nullptr;
  bool quiet = false;
  ReturnAfterZero() {}
  ReturnAfterZero(ReturnAfterZero &&o) : p(o.p) {
    o.p = nullptr;
    if (o.quiet)
      return;
    note();
  }
  ~ReturnAfterZero() {
    if (p)
      delete p;
  }
};
void sinkReturnAfterZero(ReturnAfterZero);

// CHECK-LABEL: cir.func{{.*}} @_Z17return_after_zerov()
// CHECK-NOT: cir.call @_ZN15ReturnAfterZeroD1Ev(%0)
// CHECK: cir.return
void return_after_zero() {
  ReturnAfterZero a;
  sinkReturnAfterZero(static_cast<ReturnAfterZero &&>(a));
}

// `a` and `b` share storage. The move constructor zeroes `a` and then stores
// a non-zero value into `b`, so the moved-from union's `a` is not null.
union Shared {
  Res *a;
  unsigned long b;
  Shared();
  Shared(Shared &&o) : a(o.a) {
    o.a = nullptr;
    o.b = 1;
  }
  ~Shared() {
    if (a)
      delete a;
  }
};
void sinkShared(Shared);

// CHECK-LABEL: cir.func{{.*}} @_Z12union_memberv()
// CHECK: cir.call @_ZN6SharedD1Ev(%0)
// CHECK: cir.return
void union_member() {
  Shared s;
  sinkShared(static_cast<Shared &&>(s));
}
