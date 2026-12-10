// Verify -fclangir-opt-evaluate-only turns the RefcountOpt pass
// (cir-refcount-opt) into an analysis-only / dry run: it performs its real
// detection and classification (PointsToAnalysis + LiveObjectAnalysis) --
// still emitting the applied remark and bumping the NumPairsEliminated
// ALWAYS_ENABLED_STATISTIC counter -- but skips the IR-mutating pair
// elimination, leaving the refcount inc/dec pair (the copy ctor + dtor calls)
// in place.
//
// For RefcountOpt, the evaluate-only "would-fire"
// count must equal exactly what a normal transform run fires on, with zero IR
// mutation.
//
// The -print-stats counter dump needs an asserts build, so the whole test is
// gated on it (same as vector-reserve-opt-evaluate-only.cpp in this directory).
// REQUIRES: asserts
//
// (1) The applied remark still fires under -fclangir-opt-evaluate-only (with
//     -fclangir-emit-pass-remarks + -Rpass): the pass classified the copy/dtor
//     pair as eliminable even though it did not transform.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -fclangir-opt-evaluate-only \
// RUN:   -fclangir-emit-pass-remarks -Rpass=cir-refcount-opt \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=EVAL-REMARK
//
// (2) Under evaluate-only the transform did NOT run: the refcount inc/dec pair
//     is left in place -- test_basic still contains the copy-ctor call (retain)
//     and the destructor call (release).
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -fclangir-opt-evaluate-only \
// RUN:   -emit-cir %s -o - 2>/dev/null | FileCheck %s --check-prefix=EVAL-IR
//
// (3) Control: a normal (transform) run DOES mutate the IR -- the copy-ctor and
//     destructor calls are erased from test_basic. This confirms it is
//     evaluate-only that suppressed the mutation, not the input shape.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt \
// RUN:   -emit-cir %s -o - 2>/dev/null | FileCheck %s --check-prefix=XFORM-IR
//
// (4) The applied counter is IDENTICAL with and without evaluate-only
//     (detection is unchanged): both runs report the SAME NumPairsEliminated
//     value. The single STATS check-prefix is run against BOTH command lines.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -print-stats \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -fclangir-opt-evaluate-only -print-stats \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS

namespace std {

template <typename T>
class [[gsl::Owner(T)]] shared_ptr {
  T *ptr;
  int *refcount;

public:
  shared_ptr() : ptr(nullptr), refcount(nullptr) {}
  explicit shared_ptr(T *p) : ptr(p), refcount(new int(1)) {}

  // Copy constructor (non-trivial -> generates a CallOp = the atomic "retain").
  shared_ptr(const shared_ptr &other)
      : ptr(other.ptr), refcount(other.refcount) {
    if (refcount)
      ++(*refcount);
  }

  // Destructor (non-trivial -> generates a CallOp = the atomic "release").
  ~shared_ptr() {
    if (refcount && --(*refcount) == 0) {
      delete ptr;
      delete refcount;
    }
  }

  T *get() const { return ptr; }
};

} // namespace std

// cir-refcount-opt firing site (Phase 1): the copy is constructed and then
// immediately destroyed with no use in between -> the retain/release pair
// cancels and both calls are provably eliminable.
void test_basic(const std::shared_ptr<int> &p) {
  auto copy = p;
}

// (1) Applied remark fires even under evaluate-only.
// EVAL-REMARK: remark: eliminated refcounted smart pointer copy/destroy pair{{.*}}-Rpass=cir-refcount-opt

// (2) Evaluate-only leaves the pair in place: test_basic still calls the copy
//     ctor (retain) and the destructor (release).
// EVAL-IR-LABEL: cir.func {{.*}}@_Z10test_basic
// EVAL-IR: cir.call @_ZNSt10shared_ptrIiEC1ERKS0_
// EVAL-IR: cir.call @_ZNSt10shared_ptrIiED1Ev

// (3) The transform run erases the retain/release pair from test_basic. These
//     call symbols appear ONLY in test_basic, so a global -NOT is sufficient.
// XFORM-IR-LABEL: cir.func {{.*}}@_Z10test_basic
// XFORM-IR-NOT: cir.call @_ZNSt10shared_ptrIiEC1ERKS0_
// XFORM-IR-NOT: cir.call @_ZNSt10shared_ptrIiED1Ev

// (4) Same applied-counter value in both runs: one eliminable pair -> 1.
// STATS: {{^ *}}1 cir-refcount-opt - Number of refcount pairs eliminated
