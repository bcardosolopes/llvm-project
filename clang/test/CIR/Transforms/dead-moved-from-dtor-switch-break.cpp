// dead-moved-from-dtor erases the destructor of a moved-from object only when
// every path from the move to it leaves the object empty. A `cir.break` out of
// a switch case, a case that is skipped, and a `cir.continue` all reach code
// after the switch; an object refilled or left full on such a path keeps its
// destructor.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-dead-moved-from-dtor \
// RUN:   -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

void drop(int *);
int g;

struct H {
  int *p;
  H() : p(&g) {}
  H(H &&o) : p(o.p) { o.p = nullptr; }
  H &operator=(H &&o) {
    p = o.p;
    o.p = nullptr;
    return *this;
  }
  ~H() {
    if (p)
      drop(p);
  }
};

namespace std {
template <class T> T &&move(T &t) noexcept { return static_cast<T &&>(t); }
} // namespace std

// Refilled in a case that ends in break.
// CHECK-LABEL: cir.func {{.*}}@_Z11switchWritei(
// CHECK-COUNT-6: cir.call @_ZN1HD1Ev(
// CHECK-NOT: cir.call @_ZN1HD1Ev(
// CHECK: cir.return
void switchWrite(int k) {
  H a;
  H b(std::move(a));
  switch (k) {
  case 0:
    a = H();
    break;
  default:
    break;
  }
}

// Moved from only in one case: when it is skipped, `a` stays full.
// CHECK-LABEL: cir.func {{.*}}@_Z14movedInOneCasei(
// CHECK-COUNT-3: cir.call @_ZN1HD1Ev(
// CHECK-NOT: cir.call @_ZN1HD1Ev(
// CHECK: cir.return
void movedInOneCase(int k) {
  H a;
  switch (k) {
  case 0: {
    H b(std::move(a));
    break;
  }
  default:
    break;
  }
}

// Refilled after the switch, reached from the next iteration's continue.
// CHECK-LABEL: cir.func {{.*}}@_Z12loopContinuei(
// CHECK-COUNT-5: cir.call @_ZN1HD1Ev(
// CHECK-NOT: cir.call @_ZN1HD1Ev(
// CHECK: cir.return
void loopContinue(int n) {
  H a;
  for (int i = 0; i < n; ++i) {
    switch (i) {
    case 0: {
      H b(std::move(a));
      continue;
    }
    default:
      break;
    }
    a = H();
  }
}

// Positive control: `a` stays empty on every path, and its destructor on the
// normal path goes away.
// CHECK-LABEL: cir.func {{.*}}@_Z10emptyAfteri(
// CHECK-COUNT-2: cir.call @_ZN1HD1Ev(
// CHECK-NOT: cir.call @_ZN1HD1Ev(
// CHECK: cir.return
void emptyAfter(int k) {
  H a;
  H b(std::move(a));
  switch (k) {
  case 0:
    g = 1;
    break;
  }
}
