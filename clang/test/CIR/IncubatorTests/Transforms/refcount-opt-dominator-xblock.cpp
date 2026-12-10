// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 \
// RUN:     -fcxx-exceptions -fexceptions -fclangir -fclangir-refcount-opt \
// RUN:     -emit-cir -clangir-verify-diagnostics \
// RUN:     -clangir-verify-diagnostics-only-expected \
// RUN:     -fclangir-emit-pass-remarks %s -o /dev/null
// -fclangir-emit-pass-remarks is what turns cir-refcount-opt's missed remarks on
// at all (see clangir-emit-pass-remarks-flag.cpp); it now emits one at EVERY reject
// site, including dozens inside this file's own hand-rolled std::shared_ptr. The
// only-expected level checks that the expected-remark lines below matched and
// ignores the rest, so pinning a site here does not mean re-pinning that noise.

// Tier-2 conservativeness patch 3: dominator-based extension of
// `sourceModifiedBetween`. Pre-patch, when copy and dtor lived in
// different MLIR blocks (e.g. because the copy is wrapped in a
// `cir.try synthetic cleanup` from -fexceptions), the analysis fell
// into the worst-case "scan ALL uses of source ANYWHERE" path. Any
// non-const use of the source elsewhere in the function (even strictly
// before the copy) caused a false-positive "source modified between
// copy and dtor" rejection.
//
// Post-patch, the analysis hoists copy and dtor up through their
// parent ops to find a common shared block, then scans only the ops
// on the copy→dtor path within that block (and the prefixes/suffixes
// of the copy's and dtor's enclosing blocks). Off-path writes (e.g. a
// `local.reset()` BEFORE the copy ctor) are correctly ignored.

namespace std {

template <typename T>
class [[gsl::Owner(T)]] shared_ptr {
  T *ptr;
  int *refcount;

public:
  shared_ptr() : ptr(nullptr), refcount(nullptr) {}
  explicit shared_ptr(T *p) : ptr(p), refcount(new int(1)) {}
  shared_ptr(const shared_ptr &other)
      : ptr(other.ptr), refcount(other.refcount) {
    if (refcount)
      ++(*refcount);
  }
  ~shared_ptr() {
    if (refcount && --(*refcount) == 0) {
      delete ptr;
      delete refcount;
    }
  }
  shared_ptr &operator=(const shared_ptr &other) {
    shared_ptr tmp(other);
    T *p = ptr;
    int *rc = refcount;
    ptr = tmp.ptr;
    refcount = tmp.refcount;
    tmp.ptr = p;
    tmp.refcount = rc;
    return *this;
  }
  void reset() {
    if (refcount && --(*refcount) == 0) {
      delete ptr;
      delete refcount;
    }
    ptr = nullptr;
    refcount = nullptr;
  }
  T &operator*() const { return *ptr; }
  T *get() const { return ptr; }
};

} // namespace std

int may_throw_count;
// Defined here, so the pass sees that it observes no owner count. Callers
// still treat it as a call that may throw, and it writes memory.
__attribute__((noinline)) void may_throw() { ++may_throw_count; }

// `local = other` is BEFORE the copy ctor and outside the copy's
// `cir.try synthetic` block. Pre-patch the conservative scan saw the
// assignment and rejected the elimination. Post-patch the dominator-based
// walk confines the scan to the copy→dtor window and ignores the
// pre-copy write. `local` reaches nothing but its own special members and
// accessors, so `may_throw()` cannot change it.
int test_eh_pre_assign_simple(const std::shared_ptr<int> &other) {
  std::shared_ptr<int> local(new int(3));
  local = other;
  auto copy = local; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  may_throw();
  return *copy;
}

// `local.reset()` hands `local`'s address to a member function the pass
// does not model, so code it cannot see may name `local` later, and
// `may_throw()` in the window could reset it while `copy` is still read.
int test_eh_pre_reset_simple() {
  std::shared_ptr<int> local(new int(3));
  local.reset();
  auto copy = local; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  may_throw();
  return *copy;
}
