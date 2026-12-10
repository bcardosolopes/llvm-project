// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android29 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -mllvm -cir-object-ops \
// RUN:   -mllvm -cir-object-lifetime-check=report \
// RUN:   -mllvm -cir-object-lifetime-check-each \
// RUN:   -mllvm -cir-object-lifetime-check-stats=- -emit-cir %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s

// The verifier must see on the object operations what it sees once they are
// expanded. A cir.obj.destroy keeps its body for that: the destructor call
// with its exception edges, after the object's lifetime ended. Both functions
// below call a destructor that can throw on a return path. CIRGen's cleanup
// for that call used to destroy the object again, which the verifier found at
// both points once the body was kept (before, only after
// cir-expand-object-ops). The return path now clears the object's EH flag
// before the destructor runs, so neither point finds anything.

// The shape of boost::io::detail::quoted_out: a guard and a stream sentry,
// with an early return.
struct Guard {
  Guard(int &);
  ~Guard() noexcept(false);
  void release();
};
struct Sentry {
  Sentry(int &);
  ~Sentry() noexcept(false);
  explicit operator bool() const;
};
bool put(int &);
int &quoted(int &os) {
  Guard guard(os);
  Sentry entry(os);
  if (entry) {
    if (!put(os))
      return os;
  }
  guard.release();
  return os;
}

// The shape of folly's SCOPE_SUCCESS in AsyncServerSocket::addAcceptCallback:
// a scope guard whose destructor runs a callback, an early return, then a
// try block.
template <class F> struct ScopeGuard {
  F f;
  bool dismissed = false;
  explicit ScopeGuard(F fn) : f(fn) {}
  ScopeGuard(ScopeGuard &&o) : f(o.f), dismissed(o.dismissed) {
    o.dismissed = true;
  }
  ~ScopeGuard() noexcept(false) {
    if (!dismissed)
      f();
  }
};
struct OnSuccess {};
template <class F> ScopeGuard<F> operator+(OnSuccess, F f) {
  return ScopeGuard<F>(f);
}
struct Callback {
  virtual void started() noexcept;
};
void note(bool &);
void work();
void addCallback(bool b, Callback *cb) {
  auto guard = OnSuccess() + [&] { note(b); };
  if (!b) {
    cb->started();
    return;
  }
  try {
    work();
  } catch (...) {
    throw;
  }
}

// CHECK: "point":"cirgen"
// CHECK-SAME: "violations":0
// CHECK: "point":"cir-expand-object-ops"
// CHECK-SAME: "violations":0
