// A handler that nothing reaches is erased with its try. Here an inner try in
// it, flattened first, leaves the calls of its nested array scope unwinding
// to a block of the enclosing scope. Erasing the handler followed those edges
// out of its region and erased blocks twice, so the compile crashed.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes -w %s -o - | FileCheck %s

static unsigned trace = 0;
static void tr(unsigned v) { trace = trace * 31u + v; }
struct G { unsigned id; G(unsigned i) : id(i) { tr(1000 + i); } ~G() { tr(2000 + id); } };
struct P { unsigned a, b; };
struct T {
  T *self;
  unsigned v;
  T(unsigned v) : self(this), v(v) { tr(3000 + v); }
  ~T() { tr(self == this ? 6000 + v : 999999); }
};
__attribute__((noinline)) unsigned mt(unsigned x) {
  if (x % 7 == 3)
    throw (int)x;
  return x + 1;
}
struct H { unsigned id; H(unsigned i) : id(i) { tr(8000 + i); mt(i); } ~H() { tr(9000 + id); } };
P f1(T p0) {
  if (p0.self != &p0)
    tr(888888);
  return P{0, 0};
}

inline unsigned f4(unsigned p0) {
  G g(4);
  if (0 % 3 == 0) {
    unsigned v = f1(T(p0)).a;
  }
  try {
    try { if (mt(p0) % 2) throw 3; } catch (...) { tr(4444); }
  } catch (...) {
    try { H ha[2] = {H(3u), H(mt(9))}; } catch (...) { tr(6161); }
  }
  return 0;
}

unsigned f6(P p0) { return f4(mt(6)); }

// The dead handler is gone from the function.
// CHECK-LABEL: define {{.*}}@_Z2f4j(
// CHECK-NOT: @_ZN1HC1Ej
// CHECK: {{^}$}}
// CHECK-LABEL: define {{.*}}@_Z2f61P(
