// cir-refcount-opt callee escape-modeling:
//   (1) ParamLoadedEscapes decl-vs-visible ceiling split (counter-only), and
//   (2) the InterveningUse "BenignRead" loaded-value whitelist (compare /
//       pointer-to-bool test) which must NOT extend the object's liveness.
//
// The whitelist is soundness-gated: a loaded refcounted value that is RETURNED
// (ownership transferred to the caller — the libc++ std::atomic_load shape that
// dominates the BenignRead bucket) is NOT benign and must keep being
// rejected. Whitelisting it would drop a refcount increment the caller still
// needs (a refcount underflow / double-free), so it stays an "intervening use
// of copy alloca" rejection.
//
// (A) Behavior: verify the applied/missed remarks with -clangir-verify-diagnostics.
// -fclangir-emit-pass-remarks is what turns cir-refcount-opt's missed remarks on at
// all (see clangir-emit-pass-remarks-flag.cpp); it now emits one at EVERY reject
// site, including several inside this file's own hand-rolled std::shared_ptr. The
// only-expected level checks that the expected-remark lines below matched and
// ignores the rest, so pinning a site here does not mean re-pinning that noise.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -emit-cir -clangir-verify-diagnostics \
// RUN:   -clangir-verify-diagnostics-only-expected -fclangir-emit-pass-remarks \
// RUN:   %s -o /dev/null
//
// (B) Counters: the ParamLoadedEscapes decl-vs-visible partition shows up in the
//     -print-stats dump (needs an asserts build, same gate as the other
//     evaluate-only counter tests in this directory).
// REQUIRES: asserts
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -print-stats -emit-cir %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=STATS

namespace std {
template <typename T> class [[gsl::Owner(T)]] shared_ptr {
  T *ptr;
  int *refcount;

public:
  shared_ptr() : ptr(nullptr), refcount(nullptr) {}
  explicit shared_ptr(T *p) : ptr(p), refcount(new int(1)) {}
  shared_ptr(const shared_ptr &o) : ptr(o.ptr), refcount(o.refcount) {
    if (refcount)
      ++(*refcount);
  }
  ~shared_ptr() {
    if (refcount && --(*refcount) == 0) {
      delete ptr;
      delete refcount;
    }
  }
  T &operator*() const { return *ptr; }
  T *get() const { return ptr; }
};
} // namespace std

// Positive control — a static callee that only reads through its parameter is
// "guaranteed", so both the local copy and the by-value temp are eliminated.
// This must keep firing (no regression from the Phase 2B escape-modeling).
namespace {
static int read_only(std::shared_ptr<int> q) { return *q; }
} // namespace

int caller(const std::shared_ptr<int> &p) {
  auto c = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return read_only(c); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Soundness — the std::atomic_load shape: copy from *p then RETURN the copy.
// The loaded copy value is consumed by cir.return (ownership escapes to the
// caller), so it is NOT a benign read and the pair must NOT be eliminated. This
// is the "BenignRead" population; the whitelist deliberately
// excludes return/store/call consumers, so this stays rejected.
// The remark anchors on the blocking USE (the return), not on the copy: the
// reject now routes through emitMissedRemark, which is handed the intervening
// op rather than the copy call.
std::shared_ptr<int> atomic_load_like(const std::shared_ptr<int> *p) {
  std::shared_ptr<int> q = *p;
  return q; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca at cir.load (operand 0) -> consumed by cir.return (operand 0)}}
}

// A by-value refcounted parameter whose loaded value is RETURNED. The blocking
// use is not a call at all, so this is a genuine escape -- no callee analysis
// can ever recover it. It used to be counted as "visible-body callee", i.e. as
// per-TU addressable headroom, which is what made the addressable ceiling of
// this blocker read 63% higher than it is (418 vs 256 on SPEC CPU 2026 gem5).
std::shared_ptr<int> param_returned_escapes(std::shared_ptr<int> p) {
  return p;
}

// The ParamLoadedEscapes reject is partitioned into four sub-counters whose Σ
// equals the parent. The partition is what makes the parent actionable: only
// the visible-body bucket is liftable per TU, and it was previously inflated by
// the other two. A regression that collapses them back together fails here
// rather than silently restoring the overstated ceiling.
//
// NOT exercised here: the IndirectCallee bucket. Handing a by-value
// std::shared_ptr to a function pointer does not reach it, because the load is
// consumed by the copy constructor -- a DIRECT call -- before the indirect call
// ever sees it. It is 6 of 438 sites on SPEC CPU 2026 gem5, so the shape is
// rare and was not worth contorting a fixture to reproduce; stated rather than
// left as a silent hole. LLVM omits zero-valued statistics, so a CHECK for it
// could not pass regardless.
// STATS-DAG: {{[0-9]+}} cir-refcount-opt - {{.*}}loaded param value passed to a non-guaranteed callee
// STATS-DAG: {{[0-9]+}} cir-refcount-opt - {{.*}}loaded param value reaches a visible-body callee not provably non-escaping
// STATS-DAG: {{[0-9]+}} cir-refcount-opt - {{.*}}loaded param value is stored, returned or used in a way the pass does not model
