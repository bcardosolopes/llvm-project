// dead-moved-from-dtor's interprocedural path, the escape gate and callee
// linkage. The IPA treats a call to a function that always moves from its
// parameter as the move, and erases the caller's destructor of the source.
//
// -cir-dmdt-reject-escaped (on by default) holds here as on the
// intra-procedural path: in
// `escaped`, `remember` may keep `&a`, and `refill` may store a new pointer
// into `a.p` after the call; erasing ~Owner would leak it. The call that moves
// does not itself count as an escape, so `local` still loses its destructor
// with the gate on.
//
// A callee summary is trusted only for a definition the call must reach: a
// weak definition (`weakCallee`) can be replaced at link time, so its caller
// keeps the destructor with or without the gate.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -mllvm -cir-dmdt-reject-escaped=false -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,OFF
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefixes=CHECK,ESC
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -mllvm -cir-dmdt-reject-escaped -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ESC
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -mllvm -cir-dmdt-reject-escaped -ftrivial-auto-var-init=zero \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefixes=CHECK,ESC

struct Owner {
  int *p;
  Owner() : p(nullptr) {}
  Owner(Owner &&o) : p(o.p) { o.p = nullptr; }
  ~Owner() {
    if (p)
      delete p;
  }
};
void remember(Owner *);
void refill();
void keep(Owner *);

static void consume(Owner &&w) {
  Owner t(static_cast<Owner &&>(w));
  keep(&t);
}
__attribute__((weak)) void weakCallee(Owner &&w) {
  Owner t(static_cast<Owner &&>(w));
  keep(&t);
}

// CHECK-LABEL: cir.func{{.*}} @_Z7escapedv()
// OFF-NOT: cir.call @_ZN5OwnerD1Ev(%0)
// ESC: cir.call @_ZN5OwnerD1Ev(%0)
// CHECK: cir.return
void escaped() {
  Owner a;
  remember(&a);
  consume(static_cast<Owner &&>(a));
  refill();
}

// CHECK-LABEL: cir.func{{.*}} @_Z5localv()
// CHECK-NOT: cir.call @_ZN5OwnerD1Ev(%0)
// CHECK: cir.return
void local() {
  Owner a;
  consume(static_cast<Owner &&>(a));
}

// CHECK-LABEL: cir.func{{.*}} @_Z4weakv()
// CHECK: cir.call @_ZN5OwnerD1Ev(%0)
// CHECK: cir.return
void weak() {
  Owner a;
  weakCallee(static_cast<Owner &&>(a));
}
