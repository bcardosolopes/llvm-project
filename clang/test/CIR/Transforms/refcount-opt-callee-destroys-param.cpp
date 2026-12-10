// cir-refcount-opt must not eliminate a caller-side copy when the callee
// destroys its by-value refcounted parameter. The callee-side dtor consumes
// the reference the caller's copy provides, but eliminatePair erases the
// caller-side copy while the callee-side dtor (in another function) still
// runs -- a net -1 that frees the object while owners still hold it (a
// SIGSEGV: drain lambdas copy a locked shared_ptr into a by-value
// parameter; the callee
// decref'd the un-incref'd value and the callbacks object died early).
//
// Shape notes: real libc++ shared_ptr is [[clang::trivial_abi]], which sets
// ParamDestroyedInCallee, so the callee (not the caller temp) owns the
// by-value argument on the normal path. Two arguments are needed so the
// first temp gets an EH-cleanup dtor (guarding the second temp's
// construction) that forms the copy/destroy pair; the single-arg call has no
// caller-side temp dtor at all. -fexceptions is required for the same
// reason. -fclangir-emit-pass-remarks turns the missed remarks on at all
// (see clangir-emit-pass-remarks-flag.cpp); the only-expected level ignores
// the remarks inside this file's own hand-rolled std::shared_ptr as well as
// the callee-side param-analysis remarks.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fexceptions -fclangir-refcount-opt -emit-cir \
// RUN:   -clangir-verify-diagnostics -clangir-verify-diagnostics-only-expected \
// RUN:   -fclangir-emit-pass-remarks %s -o /dev/null
//
// Counters: the new reject reason shows up in the -print-stats dump
// (needs an asserts build, same gate as the other counter tests here).
// REQUIRES: asserts
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fexceptions -fclangir-refcount-opt -print-stats -emit-cir %s \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS

namespace std {
struct _Cnt {
  int strong;
};
template <typename T> struct __attribute__((trivial_abi)) shared_ptr {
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

// Callee defined in-TU: takes shared_ptrs by value, reads them, and (because
// of trivial_abi) destroys them at scope end.
void sink(std::shared_ptr<int> p, std::shared_ptr<int> q) {
  (void)p.get();
  (void)q.get();
}

void caller() {
  std::shared_ptr<int> a(new int(1));
  std::shared_ptr<int> b(new int(2));
  sink(a, b); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] loaded copy value passed to non-guaranteed callee}}
}

// STATS-DAG: {{[0-9]+}} cir-refcount-opt - {{.*}}callee destroys its by-value refcounted parameter
