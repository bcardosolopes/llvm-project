// dead-moved-from-dtor with -cir-dmdt-reject-escaped (on by default): a
// source whose address escaped before the move keeps its destructor, since
// code after the move can write a live value back into it. In `escaped`,
// `remember` may keep `&a` and a later call may store a new pointer into
// `a.p`; eliding `~Owner` would then leak it. `=false` restores the old
// rule, which elides it.
//
// The gate builds its own points-to analysis, which treats the
// -ftrivial-auto-var-init=zero memset and the destructor call as not
// capturing, so an ordinary local still loses its destructor.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -mllvm -cir-dmdt-reject-escaped=false \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefixes=CHECK,OFF
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ESC
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -mllvm -cir-dmdt-reject-escaped \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefixes=CHECK,ESC
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -mllvm -cir-dmdt-reject-escaped \
// RUN:   -ftrivial-auto-var-init=zero -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ESC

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
void sinkO(Owner);

// CHECK-LABEL: cir.func{{.*}} @_Z7escapedv()
// OFF-NOT: cir.call @_ZN5OwnerD1Ev(%0)
// ESC: cir.call @_ZN5OwnerD1Ev(%0)
// CHECK: cir.return
void escaped() {
  Owner a;
  remember(&a);
  sinkO(static_cast<Owner &&>(a));
}

// CHECK-LABEL: cir.func{{.*}} @_Z5localv()
// CHECK-NOT: cir.call @_ZN5OwnerD1Ev(%0)
// CHECK: cir.return
void local() {
  Owner a;
  sinkO(static_cast<Owner &&>(a));
}
