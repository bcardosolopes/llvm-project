// Verify -fclangir-opt-evaluate-only turns cir-dead-moved-from-dtor into an
// analysis-only / dry run: it performs its real detection and classification (dominance / liveness
// / use-after-move gating) -- still emitting the applied remark and bumping the
// NumDMDTApplied ALWAYS_ENABLED_STATISTIC counter -- but skips the IR-mutating
// destructor erasure, leaving the moved-from destructor in place (byte-identical
// IR).
//
// The evaluate-only "would-fire"
// count must equal exactly what a normal transform run fires on, with zero IR
// mutation.
//
// The -print-stats counter dump needs an asserts build, so the whole test is
// gated on it (same as vector-reserve-opt-evaluate-only.cpp in this directory).
// REQUIRES: asserts
//
// (1) The applied remark still fires under -fclangir-opt-evaluate-only (with
//     -fclangir-emit-pass-remarks + -Rpass): the pass classified the
//     moved-from destructor as eliminable even though it did not transform.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-opt-evaluate-only \
// RUN:   -fclangir-emit-pass-remarks -Rpass=cir-dead-moved-from-dtor \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=EVAL-REMARK
//
// (2) Under evaluate-only the transform did NOT run: the destructor of the
//     moved-from source is still emitted -- the eliminated construct is
//     untouched.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-opt-evaluate-only \
// RUN:   -emit-cir %s -o - 2>/dev/null | FileCheck %s --check-prefix=EVAL-IR
//
// (3) Control: a normal (transform) run DOES mutate the IR -- the moved-from
//     source's destructor is erased. This confirms it is evaluate-only that
//     suppressed the mutation, not the input shape.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor \
// RUN:   -emit-cir %s -o - 2>/dev/null | FileCheck %s --check-prefix=XFORM-IR
//
// (4) The applied counter is IDENTICAL with and without evaluate-only
//     (detection is unchanged): both runs report the SAME NumDMDTApplied value.
//     The single STATS check-prefix is run against BOTH command lines.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -print-stats \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-opt-evaluate-only \
// RUN:   -print-stats -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS

namespace std {

template <typename T> struct remove_reference       { typedef T type; };
template <typename T> struct remove_reference<T &>  { typedef T type; };
template <typename T> struct remove_reference<T &&> { typedef T type; };

template <typename T>
typename remove_reference<T>::type &&move(T &&t) noexcept;

} // namespace std

struct Widget {
  Widget() {}
  // The pass now PROVES that destroying the moved-from
  // source is a no-op instead of assuming it, so the fixture has to model a
  // real owning type -- the move ctor clears the source and the destructor's
  // one side effect is guarded by that null test. The declaration-only move
  // ctor this file used before is now rejected as DmdtMoveCtorNotVisible.
  Widget(Widget &&o) : data(o.data) { o.data = nullptr; }
  Widget(const Widget &) = default;
  ~Widget() { if (data) delete data; }
  int *data;
};

void use(Widget &w);

// cir-dead-moved-from-dtor firing site: `a` is moved into a local `b` and never
// used again, so the destructor of the moved-from `a` is provably dead.
void test_dead_dtor() {
  Widget a;
  Widget b(std::move(a));
  use(b);
}

// (1) Applied remark fires even under evaluate-only.
// EVAL-REMARK: remark: eliminated dead moved-from destructor{{.*}}-Rpass=cir-dead-moved-from-dtor

// (2) Evaluate-only leaves the IR unchanged: the moved-from source `a` (first
//     alloca) still has its destructor call.
// EVAL-IR-LABEL: cir.func {{.*}}test_dead_dtor
// EVAL-IR: %[[A:.*]] = cir.alloca !rec_Widget
// EVAL-IR: cir.call @_ZN6WidgetD1Ev(%[[A]])

// (3) The transform run erases the moved-from source's destructor.
// XFORM-IR-LABEL: cir.func {{.*}}test_dead_dtor
// XFORM-IR: %[[A:.*]] = cir.alloca !rec_Widget
// XFORM-IR-NOT: cir.call @_ZN6WidgetD1Ev(%[[A]])

// (4) Same applied-counter value in both runs: one firing candidate -> 1.
// STATS: {{^ *}}1 cir-dead-moved-from-dtor {{.*}}per-candidate applied counter
