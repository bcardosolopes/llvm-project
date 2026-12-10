// Pinning test for how far cir-move-opt actually reaches today.
//
// The copy->move rewrite requires the source object never to be passed to any
// function, and PointsToAnalysis treats a call argument as escaping even when
// the callee is defined in this very TU and demonstrably does not leak `this`.
// So a user-provided constructor, a destructor, or an ordinary member call on
// the source is each enough to block the rewrite; only `= default` construction
// plus direct field assignment gets through. Since every RAII type has a
// destructor, this is the dominant reason the pass almost never fires on real
// C++ — and it is an addressable limitation, not a fundamental one.
//
// This test records that boundary so any future loosening of the escape
// analysis shows up as a deliberate, reviewed change here.

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-move-opt \
// RUN:   -emit-cir -clangir-verify-diagnostics %s -o /dev/null
//
// The same boundary when the pass analyzes one function at a time (points-to
// PerFunction): every query is about one function's objects, so streaming
// must not move it.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-move-opt \
// RUN:   -fclangir-opt-knobs=%S/Inputs/opt-knobs-per-function.json \
// RUN:   -emit-cir -clangir-verify-diagnostics %s -o /dev/null

struct Ctor {
  int v = 0;
  Ctor(int);
  Ctor &operator=(const Ctor &o);
  Ctor &operator=(Ctor &&o);
};
Ctor::Ctor(int i) : v(i) {}
Ctor &Ctor::operator=(const Ctor &o) {
  v = o.v;
  return *this;
}
Ctor &Ctor::operator=(Ctor &&o) {
  v = o.v;
  return *this;
}

struct Dtor {
  int v = 0;
  Dtor() = default;
  ~Dtor();
  Dtor &operator=(const Dtor &o);
  Dtor &operator=(Dtor &&o);
};
Dtor::~Dtor() {}
Dtor &Dtor::operator=(const Dtor &o) {
  v = o.v;
  return *this;
}
Dtor &Dtor::operator=(Dtor &&o) {
  v = o.v;
  return *this;
}

struct Method {
  int v = 0;
  Method() = default;
  void init(int);
  Method &operator=(const Method &o);
  Method &operator=(Method &&o);
};
void Method::init(int i) { v = i; }
Method &Method::operator=(const Method &o) {
  v = o.v;
  return *this;
}
Method &Method::operator=(Method &&o) {
  v = o.v;
  return *this;
}

struct Plain {
  int v = 0;
  Plain() = default;
  Plain &operator=(const Plain &o);
  Plain &operator=(Plain &&o);
};
Plain &Plain::operator=(const Plain &o) {
  v = o.v;
  return *this;
}
Plain &Plain::operator=(Plain &&o) {
  v = o.v;
  return *this;
}

// A user-provided constructor call on the source blocks the rewrite.
void blocked_by_ctor() {
  Ctor a(7), b(0);
  // expected-remark@+1 {{[CIR-PASS-MISSED:cir-move-opt] copied object may have escaped}}
  b = a;
}

// A destructor call on the source blocks the rewrite.
void blocked_by_dtor() {
  Dtor a, b;
  a.v = 7;
  // expected-remark@+1 {{[CIR-PASS-MISSED:cir-move-opt] copied object may have escaped}}
  b = a;
}

// An ordinary member call on the source blocks the rewrite.
void blocked_by_method() {
  Method a, b;
  a.init(7);
  // expected-remark@+1 {{[CIR-PASS-MISSED:cir-move-opt] copied object may have escaped}}
  b = a;
}

// Only this shape gets through: defaulted construction and field assignment.
void fires() {
  Plain a, b;
  a.v = 7;
  // expected-remark@+1 {{[CIR-PASS:cir-move-opt] transformed copy into move}}
  b = a;
}
