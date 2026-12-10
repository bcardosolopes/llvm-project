// dead-moved-from-dtor erases the destructor of a moved-from object only if
// nothing can give the object a live value again after the move. A
// constructor that keeps the address of its source, the move itself or a
// copy made before it, lets code after the move write the source through
// that address, so the destructor stays. A move that keeps nothing still
// loses its dead destructor.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-dead-moved-from-dtor \
// RUN:   -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

int count;

struct H;
H *last;
// The move keeps the address of its source.
struct H {
  int *p;
  H() : p(nullptr) {}
  H(H &&o) : p(o.p) {
    o.p = nullptr;
    last = &o;
  }
  ~H() {
    if (p)
      ++*p;
  }
};

// The normal-path and cleanup destructors of `a` and `b` all stay.
// CHECK-LABEL: cir.func {{.*}}@_Z11moveKeepsItv(
// CHECK-COUNT-3: cir.call @_ZN1HD1Ev(
// CHECK-NOT: cir.call @_ZN1HD1Ev(
// CHECK: cir.return
void moveKeepsIt() {
  H a;
  a.p = &count;
  H b(static_cast<H &&>(a));
  last->p = &count;
}

struct K;
K *seen;
// A copy made before the move keeps the address of its source.
struct K {
  int *p;
  K() : p(nullptr) {}
  K(const K &o) : p(nullptr) { seen = const_cast<K *>(&o); }
  K(K &&o) : p(o.p) { o.p = nullptr; }
  ~K() {
    if (p)
      ++*p;
  }
};

// CHECK-LABEL: cir.func {{.*}}@_Z11copyKeepsItv(
// CHECK-COUNT-5: cir.call @_ZN1KD1Ev(
// CHECK-NOT: cir.call @_ZN1KD1Ev(
// CHECK: cir.return
void copyKeepsIt() {
  K a;
  a.p = &count;
  K c(a);
  K b(static_cast<K &&>(a));
  seen->p = &count;
}

// Positive control: the moves keep nothing, and the destructors of the two
// moved-from objects go away; only `d`'s three remain.
// CHECK-LABEL: cir.func {{.*}}@_Z10plainMovesv(
// CHECK-COUNT-3: cir.call @_ZN1KD1Ev(
// CHECK-NOT: cir.call @_ZN1KD1Ev(
// CHECK: cir.return
void plainMoves() {
  K a;
  a.p = &count;
  K b(static_cast<K &&>(a));
  K d(static_cast<K &&>(b));
}
