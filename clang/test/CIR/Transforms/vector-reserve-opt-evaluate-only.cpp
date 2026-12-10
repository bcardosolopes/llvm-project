// Verify -fclangir-opt-evaluate-only turns the VectorReserveOpt pass
// (cir-vector-reserve-opt) into an analysis-only / dry run: it performs its
// real detection and classification -- still emitting the applied remark and
// bumping the NumVRCapacityChecksEliminated ALWAYS_ENABLED_STATISTIC counter --
// but skips the IR-mutating transform, leaving the IR byte-identical.
//
// The evaluate-only "would-fire"
// count must equal exactly what a normal transform run fires on, with zero IR
// mutation.
//
// The -print-stats counter dump needs an asserts build, so the whole test is
// gated on it (same as vector-autoreserve-opt-counters.cpp in this directory).
// REQUIRES: asserts
//
// (1) The applied remark still fires under -fclangir-opt-evaluate-only (with
//     -fclangir-emit-pass-remarks + -Rpass): the pass classified the capacity
//     checks as eliminable even though it did not transform.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-vector-reserve-opt -fclangir-opt-evaluate-only \
// RUN:   -fclangir-emit-pass-remarks -Rpass=cir-vector-reserve-opt \
// RUN:   -emit-cir %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefixes=EVAL-REMARK,AUTO-REMARK
//
// (2) Under evaluate-only the transform did NOT run: the safe push_back calls
//     keep their normal form and are NOT annotated with
//     cir.vector_capacity_guaranteed -- the eliminated construct is untouched.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-vector-reserve-opt -fclangir-opt-evaluate-only \
// RUN:   -emit-cir %s -o - 2>/dev/null \
// RUN:   | FileCheck %s --check-prefixes=EVAL-IR,AUTO-EVAL-IR
//
// (3) Control: a normal (transform) run DOES mutate the IR -- the same calls
//     gain the cir.vector_capacity_guaranteed annotation. This confirms it is
//     evaluate-only that suppressed the mutation, not the input shape.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-vector-reserve-opt \
// RUN:   -emit-cir %s -o - 2>/dev/null \
// RUN:   | FileCheck %s --check-prefixes=XFORM-IR,AUTO-XFORM-IR
//
// (4) The applied counter is IDENTICAL with and without evaluate-only
//     (detection is unchanged): both runs report the SAME
//     NumVRCapacityChecksEliminated value. The single STATS check-prefix is run
//     against BOTH command lines.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-vector-reserve-opt -print-stats \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-vector-reserve-opt -fclangir-opt-evaluate-only -print-stats \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS

typedef __typeof__(sizeof(int)) size_t;

namespace std {

template <typename T>
class vector {
  T *_start;
  T *_finish;
  T *_end_of_storage;

public:
  typedef T value_type;
  typedef size_t size_type;

  vector() : _start(0), _finish(0), _end_of_storage(0) {}
  ~vector();

  size_t size() const { return size_t(_finish - _start); }
  size_t capacity() const { return size_t(_end_of_storage - _start); }

  void reserve(size_type __n);
  void push_back(const T &value);
};

} // namespace std

// cir-vector-reserve-opt firing site: reserve(N) then exactly N push_backs ->
// the capacity check on each push_back is provably redundant.
void test_constant_sequential() {
  std::vector<int> v;
  v.reserve(3);
  v.push_back(1);
  v.push_back(2);
  v.push_back(3);
}

// (1) Applied remark fires even under evaluate-only. DAG because the same run
//     also matches AUTO-REMARK below and the auto-insert remark is emitted
//     before the capacity-check remarks (order-independent across the two).
// EVAL-REMARK-DAG: remark: eliminated capacity check{{.*}}-Rpass=cir-vector-reserve-opt

// (2) Evaluate-only leaves the IR unchanged: the function and its push_back
//     calls are still present, and none is annotated as capacity-guaranteed.
// EVAL-IR: cir.func {{.*}}test_constant_sequential
// EVAL-IR-NOT: cir.vector_capacity_guaranteed

// (3) The transform run annotates the safe calls (IR is mutated).
// XFORM-IR: cir.vector_capacity_guaranteed

// (4) Same applied-counter value in both runs: reserve(3) + 3 push_backs -> 3.
// STATS-DAG: {{^ *}}3 cir-vector-reserve-opt {{.*}}capacity checks eliminated (straight-line)

//===----------------------------------------------------------------------===//
// Auto-insert path.
//
// Before this fix, the auto-insert path's classify + counters + remarks lived
// INSIDE the mutating insertAutoReserves(), which evaluate-only skipped whole,
// so evaluate-only wrongly reported 0 auto-inserts. Now detect/transform are
// split: classify + NumVRReserveInserted + the applied remark run
// unconditionally, and only the reserve(N) synthesis is gated.
//===----------------------------------------------------------------------===//

// A const-trip push_back loop over a freshly default-constructed vector with no
// prior reserve -> the pass auto-inserts reserve(10). reserve() is instantiated
// in this TU (referenced by test_constant_sequential above), so the call is
// linkable.
void test_autoinsert_const_loop() {
  std::vector<int> v;
  for (int i = 0; i < 10; ++i)
    v.push_back(i);
}

// (5) The auto-insert applied remark fires under evaluate-only (same run as
//     EVAL-REMARK): the pass classified the loop as auto-reservable even though
//     it did not synthesize the reserve() call.
// AUTO-REMARK-DAG: remark: auto-inserted reserve() before push_back loop{{.*}}-Rpass=cir-vector-reserve-opt

// (6) Under evaluate-only the auto-insert did NOT mutate the IR: no synthesized
//     reserve() call is emitted into the function and the loop push is NOT
//     annotated capacity-guaranteed. The trailing cir.return bounds the -NOT
//     range to this function.
// AUTO-EVAL-IR-LABEL: cir.func {{.*}}test_autoinsert_const_loop
// AUTO-EVAL-IR-NOT: cir.call {{.*}}reserve
// AUTO-EVAL-IR-NOT: cir.vector_capacity_guaranteed
// AUTO-EVAL-IR: cir.return

// (7) Control: the transform run DOES synthesize the reserve() call for it.
// AUTO-XFORM-IR-LABEL: cir.func {{.*}}test_autoinsert_const_loop
// AUTO-XFORM-IR: cir.call {{.*}}reserve

// The upper-bound variant (broadening #2): a CONDITIONAL push_back under a
// const trip count within [kAutoReserveMinConstN, kAutoReserveUpperBoundConstCap]
// -> reserve(10) is a valid UPPER bound. This exercises the second applied
// counter, NumVRReserveInsertedUpperBound, which the seam must also report
// under evaluate-only.
void test_autoinsert_upper_bound(int mask) {
  std::vector<int> v;
  for (int i = 0; i < 10; ++i)
    if (i & mask)
      v.push_back(i);
}

// (8) The upper-bound applied remark fires under evaluate-only too.
// AUTO-REMARK-DAG: remark: auto-inserted reserve() (upper bound; conditional push_back) before loop{{.*}}-Rpass=cir-vector-reserve-opt

// (9) ... with no IR mutation. This function is last in the TU, so the -NOT
//     patterns cover it to end-of-input.
// AUTO-EVAL-IR-LABEL: cir.func {{.*}}test_autoinsert_upper_bound
// AUTO-EVAL-IR-NOT: cir.call {{.*}}reserve
// AUTO-EVAL-IR-NOT: cir.vector_capacity_guaranteed

// (10) Control: the transform run DOES synthesize the upper-bound reserve().
// AUTO-XFORM-IR-LABEL: cir.func {{.*}}test_autoinsert_upper_bound
// AUTO-XFORM-IR: cir.call {{.*}}reserve

// (11) Both auto-insert applied counters are IDENTICAL (and non-zero) with and
//      without evaluate-only -- the bug this fix closes. NumVRReserveInserted
//      counts both firing loops; NumVRReserveInsertedUpperBound counts only the
//      conditional-push one. The STATS prefix runs against BOTH command lines.
// STATS-DAG: {{^ *}}2 cir-vector-reserve-opt {{.*}}reserve(N) auto-inserted before a push_back loop (applied)
// STATS-DAG: {{^ *}}1 cir-vector-reserve-opt {{.*}}reserve(N) auto-inserted as an UPPER BOUND before a loop with a conditional push_back (applied)
