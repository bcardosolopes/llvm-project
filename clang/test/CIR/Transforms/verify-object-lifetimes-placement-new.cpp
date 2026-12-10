// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android29 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -mllvm -cir-object-ops \
// RUN:   -mllvm -cir-object-lifetime-check=error \
// RUN:   -mllvm -cir-object-lifetime-check-debug -emit-cir %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s
// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android29 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -mllvm -cir-object-ops \
// RUN:   -mllvm -cir-object-lifetime-check=error \
// RUN:   -mllvm -cir-object-lifetime-check-debug -emit-cir %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=REINIT

// Uses of placement new that are valid C++ and that the object lifetime
// verifier rejected under -cir-object-ops.

void *operator new(decltype(sizeof(0)), void *p) noexcept;

struct P {
  P(int);
  ~P();
  int *p;
};

// A placement new into a union member. Its constructor can throw, and the
// cleanup on that path destroys the union. That destruction belongs to the
// union, not to the member's construction.
union U {
  P p;
  int raw;
  U() {}
  ~U() {}
};
// CHECK: object-lifetime[cirgen] _Z11unionMemberv 'u': proved
void unionMember() {
  U u;
  new (&u.p) P(1);
}

// A placement new over a live object reuses its storage, which ends that
// object's lifetime without its destructor ([basic.life]).
// CHECK: object-lifetime[cirgen] _Z12overLiveSlotv 'a': proved
void overLiveSlot() {
  P a(1);
  new (&a) P(2);
}

// An explicit destructor, then a placement new into the same slot, then the
// slot's own destructor at the end of the scope. If the new constructor
// threw, the unwind path would destroy the slot a second time; the program
// relies on it not throwing, which the verifier cannot prove, so the slot is
// unproved rather than a violation. With a constructor that cannot throw
// there is no such path, and the slot is proved.
// REINIT-DAG: object-lifetime[cirgen] _Z14destroyThenNewv 'a': unproved
void destroyThenNew() {
  P a(1);
  a.~P();
  new (&a) P(2);
}
struct Q {
  Q(int) noexcept;
  ~Q();
  int *p;
};
// REINIT-DAG: object-lifetime[cirgen] _Z21destroyThenNewNothrowv 'a': proved
void destroyThenNewNothrow() {
  Q a(1);
  a.~Q();
  new (&a) Q(2);
}

// The verifier still reports a construction over a live object that does
// not go through `void *`, as a pass that constructs twice would leave.
// See verify-object-lifetimes.cir.
