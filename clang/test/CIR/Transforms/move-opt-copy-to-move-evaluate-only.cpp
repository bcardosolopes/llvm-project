// Verify -fclangir-opt-evaluate-only turns the MoveOpt pass copy->move
// sub-transform (cir-move-opt) into an analysis-only / dry run: it performs its
// real detection and classification (dominance/liveness gating) -- still
// emitting the applied remark and bumping the NumMOCopyToMove
// ALWAYS_ENABLED_STATISTIC counter -- but skips the IR-mutating callee rewrite,
// leaving the copy in place (byte-identical IR).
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
//     -fclangir-emit-pass-remarks + -Rpass): the pass classified the copy as a
//     valid copy->move even though it did not transform.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-move-opt -fclangir-opt-evaluate-only \
// RUN:   -fclangir-emit-pass-remarks -Rpass=cir-move-opt \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=EVAL-REMARK
//
// (2) Under evaluate-only the transform did NOT run: the assignment keeps its
//     copy form (operator=(const A&) == @_ZN1AaSERKS_) and is NOT rewritten to
//     the move assignment -- the copied construct is untouched.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-move-opt -fclangir-opt-evaluate-only \
// RUN:   -emit-cir %s -o - 2>/dev/null | FileCheck %s --check-prefix=EVAL-IR
//
// (3) Control: a normal (transform) run DOES mutate the IR -- the same call is
//     rewritten to the move assignment (operator=(A&&) == @_ZN1AaSEOS_). This
//     confirms it is evaluate-only that suppressed the mutation, not the input.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-move-opt \
// RUN:   -emit-cir %s -o - 2>/dev/null | FileCheck %s --check-prefix=XFORM-IR
//
// (4) Every counter is IDENTICAL with and without evaluate-only (detection is
//     unchanged): both runs report the SAME NumMOCopyToMove and the SAME value
//     for each of the nine reject reasons. The single STATS check-prefix is run
//     against BOTH command lines.
//
//     -fcxx-exceptions/-fexceptions are on here and nowhere else in this file:
//     they are what lets the copy and the move of `Diverge` disagree about
//     `nothrow`, and the runs above deliberately keep the plain configuration so
//     the IR checks stay minimal.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -fclangir-move-opt -print-stats \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -fclangir-move-opt \
// RUN:   -fclangir-opt-evaluate-only -print-stats \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS

struct A {
  A() = default;
  A(A &&) = default;
  A(const A &) = default;
  A &operator=(A &&);
  A &operator=(const A &);
  int i;
};

A &A::operator=(A &&) = default;
A &A::operator=(const A &) = default;

// cir-move-opt firing site: `b = a;` is the last use of `a`, so the copy
// assignment is provably rewritable into a move assignment.
void test_copy_to_move() {
  A a, b;
  b = a;
}

// --- one site per reject reason ---------------------------------------------
//
// The reject counters are the other half of the evaluate-only census: a
// candidate the pass declines still has to be accounted for, otherwise the
// "would-fire" number cannot be read against the population it came from. Each
// site below is charged to exactly one reason, in isolation, so a future gate
// that starts stealing candidates from an earlier gate shows up as a STATS
// diff rather than as a silently redistributed total.
//
// Everything here reuses A's copy assignment where the reject depends on the
// SHAPE of the operands, and introduces a purpose-built record only where the
// reject depends on the record's own special members.

// ConstSource: a move assignment would write through a const object.
void test_reject_const_source() {
  const A a{};
  A b;
  b = a;
}

// SelfAssign: source and destination are the same object.
void test_reject_self_assign() {
  A a;
  a = a;
}

// UnknownPointee: a global source does not resolve to an alloca, so
// PointsToAnalysis models it as unknown.
A global_a;
void test_reject_unknown_pointee() {
  A b;
  b = global_a;
}

// Escaped: the address of the source was handed to another call, so it cannot
// be proven dead. Per the phase-1 audit this is the dominant blocker in real
// code -- any user constructor, destructor or ordinary member call qualifies.
void sink(A *);
void test_reject_escaped() {
  A a;
  sink(&a);
  A b;
  b = a;
}

// NotLastUse: `a` is read after the copy, so moving from it would be observed.
// Reading a member passes an int, not a pointer, so this is a liveness reject
// and not an escape.
void observe(int);
void test_reject_not_last_use() {
  A a, b;
  b = a;
  observe(a.i);
}

// NoMoveFunc: the record has no move constructor to rewrite the callee to.
// Two candidates, not one: the complete-object (C1) copy constructor delegates
// to the base-object (C2) variant, and that delegation is itself a copy call.
struct NoMove {
  NoMove() = default;
  NoMove(const NoMove &);
  int i;
};
NoMove::NoMove(const NoMove &o) { i = o.i; }
void test_reject_no_move_func() {
  NoMove a;
  NoMove b(a);
}

// An out-of-line move constructor: clang emits both structor variants, C1 and
// C2, and with no virtual bases they share a signature. This used to be the
// MoveFuncAmbiguous site -- two callees matched the copy's signature and
// neither could be picked, which made every such record invisible to the pass
// (31% of the candidate population in one app). The variant on `#cir.cxx_ctor`
// now separates them, so both candidates here get resolved and go on to be
// judged on their merits: the explicit copy below is rewritten, and the
// C1 -> C2 copy delegation is charged to UnknownPointee, because inside C1 the
// source is a parameter rather than an alloca.
struct Ambig {
  Ambig() = default;
  Ambig(const Ambig &);
  Ambig(Ambig &&);
  int i;
};
Ambig::Ambig(const Ambig &o) { i = o.i; }
Ambig::Ambig(Ambig &&o) { i = o.i; }
void test_structor_variant_resolved() {
  Ambig a;
  Ambig b(a);
}

// ExtraCallArgs: the pass identifies the copied-from object positionally, as
// operand 1, which only holds for a (this, source) call. A copy constructor
// with a DEFAULT ARGUMENT is still a copy constructor -- `isCopyConstructor()`
// is true as long as every parameter after the first has a default -- but its
// call has a third operand, so operand 1 is no longer the source.
//
// This is not a corner case: one app's census charges 163 sites
// here. The VTT of a base-object constructor is the other shape the guard is
// written for, and that one does NOT occur -- CIRGen emits the complete-object
// constructor of a class with a virtual base in full rather than delegating to
// the base-object variant (checked directly with `struct D : virtual B`).
// Two candidates again: the C1 -> C2 delegation and the explicit copy.
struct DefaultArg {
  DefaultArg() = default;
  DefaultArg(const DefaultArg &, int tag = 0);
  DefaultArg(DefaultArg &&, int tag = 0);
  int i;
};
DefaultArg::DefaultArg(const DefaultArg &o, int tag) { i = o.i + tag; }
DefaultArg::DefaultArg(DefaultArg &&o, int tag) { i = o.i + tag; }
void test_reject_extra_call_args() {
  DefaultArg a;
  DefaultArg b(a);
}

// NoexceptDivergence: the copy cannot throw and the move can, so the rewrite
// would introduce a throwing call on a path that provably could not throw. The
// move body has to actually be able to unwind -- clang's TryMarkNoThrow stamps
// `nothrow` on any definition whose body contains nothing that can throw, so a
// move that merely lacks the specifier still ends up agreeing with the copy.
void may_throw();
struct Diverge {
  Diverge() = default;
  Diverge &operator=(const Diverge &) noexcept;
  Diverge &operator=(Diverge &&);
  int i;
};
Diverge &Diverge::operator=(const Diverge &o) noexcept {
  i = o.i;
  return *this;
}
Diverge &Diverge::operator=(Diverge &&o) {
  may_throw();
  i = o.i;
  return *this;
}
void test_reject_noexcept_divergence() {
  Diverge a, b;
  b = a;
}

// (1) Applied remark fires even under evaluate-only.
// EVAL-REMARK: remark: transformed copy into move{{.*}}-Rpass=cir-move-opt

// (2) Evaluate-only leaves the IR unchanged: the call still targets the copy
//     assignment operator; the move assignment operator is NOT called here.
// EVAL-IR-LABEL: cir.func {{.*}}test_copy_to_move
// EVAL-IR: cir.call @_ZN1AaSERKS_(
// EVAL-IR-NOT: cir.call @_ZN1AaSEOS_(

// (3) The transform run rewrites the call to the move assignment operator.
// XFORM-IR-LABEL: cir.func {{.*}}test_copy_to_move
// XFORM-IR: cir.call @_ZN1AaSEOS_(

// (4) Same counter values in both runs -- the whole census, not just the
//     applied count. -print-stats omits a counter that is still zero, so every
//     line below is also an assertion that the reason is reachable at all.
//
//     The thirteen candidates in this file partition as
//     2 applied + 1 const + 1 escaped + 2 no-move + 1 noexcept
//     + 1 not-last-use + 1 self-assign + 2 unknown + 2 extra-args = 13.
//
//     MoveFuncAmbiguous has no line here and no site above: now that the
//     structor variant is recorded, no C++ source reaches it. A record has at
//     most one move constructor, so two candidates surviving both the
//     signature filter and the variant tie-break cannot be spelled. It is
//     still reachable from hand-written IR, and covered there --
//     @ambiguous_site in move-opt-structor-variants.cir.
// STATS-DAG: {{^ *}}2 cir-move-opt {{.*}}copy constructors transformed into move constructors
// STATS-DAG: {{^ *}}2 cir-move-opt {{.*}}copy call has parameters beyond
// STATS-DAG: {{^ *}}1 cir-move-opt {{.*}}the copied-from object is const
// STATS-DAG: {{^ *}}1 cir-move-opt {{.*}}pointee may have escaped
// STATS-DAG: {{^ *}}2 cir-move-opt {{.*}}no move constructor/assignment available
// STATS-DAG: {{^ *}}1 cir-move-opt {{.*}}the copy is noexcept and the move is not
// STATS-DAG: {{^ *}}1 cir-move-opt {{.*}}copied object alive after the copy
// STATS-DAG: {{^ *}}1 cir-move-opt {{.*}}source and destination may be the same object
// STATS-DAG: {{^ *}}2 cir-move-opt {{.*}}pointee may be unknown
