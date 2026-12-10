// dead-moved-from-dtor erases the destructor of a moved-from object only if
// nothing can give the object a live value again after the move. Any
// constructor or assignment that keeps the address of the object it builds,
// or of an argument, lets later code write the object through that address:
// a default constructor (also one whose parameters all have defaults), the
// copy or move constructor of the object itself, and a constructor run in a
// factory, since copy elision builds the factory's result in the caller's
// slot, also through a factory that returns another factory's result. Each
// keeps the destructor; constructors and factories that keep no address
// still lose it.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-dead-moved-from-dtor \
// RUN:   -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

int count;
namespace std {
template <class T> T &&move(T &t) noexcept { return static_cast<T &&>(t); }
} // namespace std
#define MOVE_AND_DTOR(NAME)                                                    \
  NAME(NAME &&o) : p(o.p) { o.p = nullptr; }                                   \
  ~NAME() {                                                                    \
    if (p)                                                                     \
      ++*p;                                                                    \
  }

// The default constructor keeps `this`.
struct D;
D *lastD;
struct D {
  int *p = nullptr;
  D() { lastD = this; }
  MOVE_AND_DTOR(D)
};
// CHECK-LABEL: cir.func {{.*}}@_Z11defaultCtorv(
// CHECK-COUNT-3: cir.call @_ZN1DD1Ev(
// CHECK-NOT: cir.call @_ZN1DD1Ev(
// CHECK: cir.return
void defaultCtor() {
  D a;
  a.p = &count;
  D b(std::move(a));
  lastD->p = &count;
}

// A constructor whose parameters all have defaults, called with an argument,
// registers `this` there.
struct R;
struct Reg {
  R *last = nullptr;
};
struct R {
  int *p = nullptr;
  R(Reg *r = nullptr) {
    if (r)
      r->last = this;
  }
  MOVE_AND_DTOR(R)
};
// CHECK-LABEL: cir.func {{.*}}@_Z13defaultedArgsv(
// CHECK-COUNT-3: cir.call @_ZN1RD1Ev(
// CHECK-NOT: cir.call @_ZN1RD1Ev(
// CHECK: cir.return
void defaultedArgs() {
  Reg reg;
  R a(&reg);
  a.p = &count;
  R b(std::move(a));
  reg.last->p = &count;
}

// The copy constructor that builds the object keeps `this`.
struct C;
C *lastC;
struct C {
  int *p = nullptr;
  C() {}
  C(const C &) { lastC = this; }
  MOVE_AND_DTOR(C)
};
// CHECK-LABEL: cir.func {{.*}}@_Z12copyKeepsDstv(
// CHECK-COUNT-5: cir.call @_ZN1CD1Ev(
// CHECK-NOT: cir.call @_ZN1CD1Ev(
// CHECK: cir.return
void copyKeepsDst() {
  C proto;
  C a(proto);
  a.p = &count;
  C b(std::move(a));
  lastC->p = &count;
}

// The move constructor that builds the object keeps `this`.
struct M;
M *lastM;
struct M {
  int *p = nullptr;
  bool keep = false;
  M() {}
  M(M &&o) : p(o.p) {
    o.p = nullptr;
    if (o.keep)
      lastM = this;
  }
  ~M() {
    if (p)
      ++*p;
  }
};
// CHECK-LABEL: cir.func {{.*}}@_Z12moveKeepsDstv(
// CHECK-COUNT-5: cir.call @_ZN1MD1Ev(
// CHECK-NOT: cir.call @_ZN1MD1Ev(
// CHECK: cir.return
void moveKeepsDst() {
  M proto;
  proto.keep = true;
  M a(std::move(proto));
  a.p = &count;
  M b(std::move(a));
  lastM->p = &count;
}

// A factory whose constructor keeps `this`: copy elision builds the result
// in `a`, so `a`'s address is kept.
struct F;
F *lastF;
struct F {
  int *p = nullptr;
  explicit F(int) { lastF = this; }
  MOVE_AND_DTOR(F)
};
__attribute__((noinline)) F make() { return F(1); }
inline F makeInline() { return F(2); }
// CHECK-LABEL: cir.func {{.*}}@_Z7factoryv(
// CHECK-COUNT-3: cir.call @_ZN1FD1Ev(
// CHECK-NOT: cir.call @_ZN1FD1Ev(
// CHECK: cir.return
void factory() {
  F a = make();
  a.p = &count;
  F b(std::move(a));
  lastF->p = &count;
}
// CHECK-LABEL: cir.func {{.*}}@_Z13factoryInlinev(
// CHECK-COUNT-3: cir.call @_ZN1FD1Ev(
// CHECK-NOT: cir.call @_ZN1FD1Ev(
// CHECK: cir.return
void factoryInline() {
  F a = makeInline();
  a.p = &count;
  F b(std::move(a));
  lastF->p = &count;
}

// A factory that returns another factory's result: its own return slot is
// that callee's, at two levels and at three.
__attribute__((noinline)) F make2() { return make(); }
__attribute__((noinline)) F make3() { return make2(); }
// CHECK-LABEL: cir.func {{.*}}@_Z12factoryChainv(
// CHECK-COUNT-3: cir.call @_ZN1FD1Ev(
// CHECK-NOT: cir.call @_ZN1FD1Ev(
// CHECK: cir.return
void factoryChain() {
  F a = make2();
  a.p = &count;
  F b(std::move(a));
  lastF->p = &count;
}
// CHECK-LABEL: cir.func {{.*}}@_Z17factoryChainThreev(
// CHECK-COUNT-3: cir.call @_ZN1FD1Ev(
// CHECK-NOT: cir.call @_ZN1FD1Ev(
// CHECK: cir.return
void factoryChainThree() {
  F a = make3();
  a.p = &count;
  F b(std::move(a));
  lastF->p = &count;
}

// Positive controls: a default constructor and a factory that keep no
// address. `a`'s destructor on the normal path goes away.
struct P {
  int *p = nullptr;
  P() {}
  explicit P(int) {}
  MOVE_AND_DTOR(P)
};
P makeP() { return P(3); }
// CHECK-LABEL: cir.func {{.*}}@_Z12quietDefaultv(
// CHECK-COUNT-2: cir.call @_ZN1PD1Ev(
// CHECK-NOT: cir.call @_ZN1PD1Ev(
// CHECK: cir.return
void quietDefault() {
  P a;
  a.p = &count;
  P b(std::move(a));
}
// CHECK-LABEL: cir.func {{.*}}@_Z12quietFactoryv(
// CHECK-COUNT-2: cir.call @_ZN1PD1Ev(
// CHECK-NOT: cir.call @_ZN1PD1Ev(
// CHECK: cir.return
void quietFactory() {
  P a = makeP();
  a.p = &count;
  P b(std::move(a));
}
