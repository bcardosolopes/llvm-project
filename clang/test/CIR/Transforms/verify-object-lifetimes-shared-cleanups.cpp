// RUN: %clang_cc1 -std=c++17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -mllvm -cir-object-ops \
// RUN:   -mllvm -cir-object-lifetime-check=report \
// RUN:   -mllvm -cir-object-lifetime-check-each \
// RUN:   -mllvm -cir-object-lifetime-check-stats=- -emit-cir %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s

// The verifier flattens its copy of the function with the flattener that
// lowers the expanded code, and that flattener shares the common tails of
// cleanup landing pads. A cir.obj.destroy next to its destructor call would
// split the landing pads differently, so the copy turns each destroy whose
// body is its call alone into the call. Both views then see the same
// exception paths: here the shape of the cleanup chains that the flattener
// once shortened, whatever the flattener does with it.

struct N {
  ~N();
};
struct P {
  P &operator=(P &&) noexcept;
  ~P();
};
N make();
P getp();
void use(const N &);
struct C {
  ~C();
  P x, y;
};

void f() {
  C c;
  {
    N t = make();
    use(t);
    c.x = getp();
    N z = make();
    use(z);
    c.y = getp();
    N w = make();
    use(w);
  }
}

// CHECK: "point":"cirgen"
// CHECK-SAME: "proved":[[PROVED:[0-9]+]]
// CHECK-SAME: "violations":[[VIOLATIONS:[0-9]+]]
// CHECK: "point":"cir-expand-object-ops"
// CHECK-SAME: "proved":[[PROVED]]
// CHECK-SAME: "violations":[[VIOLATIONS]]
