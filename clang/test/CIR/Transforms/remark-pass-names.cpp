// copy->move and dead-moved-from-dtor each own their remark namespace:
// `cir-move-opt` and `cir-dead-moved-from-dtor` respectively. Back when both
// lived in one pass, every dmfd remark was tagged `cir-move-opt`, so the
// `-Rpass-missed=cir-dead-moved-from-dtor` documented for that transform
// matched nothing at all. They are separate passes now, but the names are a
// user-visible contract independent of how the code is organized.
//
// This is the pinning test for the two names. It deliberately does *not* pass
// -fclangir-emit-pass-remarks: that flag widens the pattern to `cir-.*` and
// lets every CIR remark through regardless, which would hide exactly the
// mismatch being pinned here.

// dead-moved-from-dtor reports under its own name, applied and missed alike.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor \
// RUN:   -Rpass=cir-dead-moved-from-dtor \
// RUN:   -Rpass-missed=cir-dead-moved-from-dtor \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=DMFD

// ...and under no other name: filtering on the copy->move pass must not pick up
// a single dead-moved-from-dtor remark.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor \
// RUN:   -Rpass=cir-move-opt -Rpass-missed=cir-move-opt \
// RUN:   -emit-cir %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NONE --allow-empty

// With both transforms on, `cir-move-opt` selects the copy->move remark and
// only that one, even though dead-moved-from-dtor also fires on this file.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-move-opt -fclangir-dead-moved-from-dtor \
// RUN:   -mllvm -cir-move-opt-require-equivalence=false -Rpass=cir-move-opt \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=C2M

// DMFD-DAG: remark: eliminated dead moved-from destructor {{\[}}-Rpass=cir-dead-moved-from-dtor{{\]}}
// DMFD-DAG: remark: dead-moved-from-dtor: rejected: {{.*}}{{\[}}-Rpass-missed=cir-dead-moved-from-dtor{{\]}}

// NONE-NOT: remark:

// C2M: remark: transformed copy into move {{\[}}-Rpass=cir-move-opt{{\]}}
// C2M-NOT: remark: eliminated dead moved-from destructor

void release(int);

// The move ctor and the destructor are defined inline because the pass will
// not eliminate a destructor whose moved-from state it cannot see;
// with out-of-line bodies dmfd_applied below is rejected as
// MoveCtorNotVisible and the applied remark this test pins never appears. The
// move clears `v` and the destructor's one side effect is guarded by it, so
// destroying a moved-from W is provably a no-op.
struct W {
  int v;
  W() : v(0) {}
  W(const W &o);
  W(W &&o) : v(o.v) { o.v = 0; }
  ~W() {
    if (v)
      release(v);
  }
  int get() const;
};
void use(int);

// Applied: the source is dead after the move, so its destructor goes.
void dmfd_applied() {
  W a;
  W b(static_cast<W &&>(a));
  use(b.get());
}

// Missed: the source is read after the move, so the destructor has to stay.
void dmfd_missed() {
  W a;
  W b(static_cast<W &&>(a));
  use(a.get());
}

struct T {
  int v = 42;
  T() = default;
  T &operator=(const T &o);
  T &operator=(T &&o);
};
T &T::operator=(const T &o) {
  v = o.v;
  return *this;
}
T &T::operator=(T &&o) {
  v = o.v;
  o.v = -1;
  return *this;
}

// The copy->move firing site: `a` is dead after the assignment.
int copy_to_move() {
  T a;
  T b;
  b.v = 0;
  b = a;
  return b.v;
}
