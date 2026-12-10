// cir-refcount-opt must not eliminate a copy whose destination is a subobject
// (lambda capture, struct member) rather than a standalone alloca. The pass's
// use-walks only see SSA uses of the member pointer, so destruction and uses
// routed through the enclosing object -- the parent move/copy ctor, the parent
// dtor, any call taking the parent -- are invisible. Worse, the only explicit
// dtor on the member address may be a conditional EH-cleanup dtor guarding a
// LATER member's construction, while the real destruction runs via the parent
// dtor. Eliminating the copy then leaves the member uninitialized on the
// normal path: the parent move hands garbage to consumers and a later inc/dec
// faults on it (a SIGSEGV: ldadd on a garbage control block, from lambda
// captures).
//
// (A) Behavior: the capture copy is rejected with the subobject reason.
// -fexceptions is required: without EH there is no cleanup dtor and the copy
// is silently skipped (no pair forms), which is safe but does not exercise
// this gate. -fclangir-emit-pass-remarks turns the missed remarks on at all
// (see clangir-emit-pass-remarks-flag.cpp); the only-expected level ignores
// the remarks inside this file's own hand-rolled std::shared_ptr.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fexceptions -fclangir-refcount-opt -emit-cir \
// RUN:   -clangir-verify-diagnostics -clangir-verify-diagnostics-only-expected \
// RUN:   -fclangir-emit-pass-remarks %s -o /dev/null
//
// (B) Counters: the new reject reason shows up in the -print-stats dump
// (needs an asserts build, same gate as the other counter tests here).
// REQUIRES: asserts
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fexceptions -fclangir-refcount-opt -print-stats -emit-cir %s \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS

namespace std {
struct _Cnt {
  int strong;
};
template <typename T> struct shared_ptr {
  T *_p = nullptr;
  _Cnt *_c = nullptr;
  shared_ptr() = default;
  shared_ptr(T *p) : _p(p), _c(new _Cnt{1}) {}
  shared_ptr(const shared_ptr &o) : _p(o._p), _c(o._c) {
    if (_c)
      ++_c->strong;
  }
  shared_ptr(shared_ptr &&o) noexcept : _p(o._p), _c(o._c) {
    o._p = nullptr;
    o._c = nullptr;
  }
  ~shared_ptr() {
    if (_c && --_c->strong == 0) {
      delete _p;
      delete _c;
    }
  }
  T *get() const { return _p; }
};
} // namespace std

struct Svc {
  template <typename F> void addTask(F f) { (void)f; }
  void pub(const std::shared_ptr<int> &afp, std::shared_ptr<int> sub);
};

// The first capture's copy is a plain cir.call whose member address feeds a
// conditional EH-cleanup dtor (guarding the second capture's construction).
// Pre-fix this pair was eliminated, leaving the capture uninitialized.
void Svc::pub(const std::shared_ptr<int> &afp, std::shared_ptr<int> sub) {
  auto lam = [afp, sub]() { (void)afp; (void)sub; }; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] copy destination is a subobject whose enclosing object has uses invisible to this analysis}}
  addTask(static_cast<decltype(lam) &&>(lam));
}

// STATS-DAG: {{[0-9]+}} cir-refcount-opt - {{.*}}copy destination is a subobject
