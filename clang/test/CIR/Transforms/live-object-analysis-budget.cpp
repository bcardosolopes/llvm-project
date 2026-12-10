// LiveObjectAnalysis has two budgets -- MaxFunctionOperations (5000 CIR ops,
// verdict-identical to PointsToAnalysis's walk of the same name: one walk
// counts every op in the function, so the two analyses surrender the same
// functions) and MaxLiveSetSize (1024 simultaneously live objects, a tripwire
// inside the fixpoint for dense-but-small functions the op-count pre-check
// passes). Exceeding either surrenders the FUNCTION, and every query answers
// conservatively for it: isLastUse reports false, getIn/getOut answer empty
// (the reject direction for both consumers).
//
// Surrenders are counted, not remarked -- the same rule PointsToAnalysis
// applies to its own per-function surrenders (its MIXED case pins remark-free
// surrender): a remark per TU per consumer would restate what the downstream
// per-site rejects already say at each site in the surrendered function. The
// single NumLiveObjectBailedFunctions counter is serialized into
// .cir_opportunity under -fclangir-opt-evaluate-only as a
// "cir-live-object-analysis" pass entry (no `applied`: an analysis transforms
// nothing), read straight out of the TrackingStatistics so this works on the
// release toolchain -- and release is the one that matters, since a bailed
// function reports no error and every consumer silently degrades.
//
// The counters tally ANALYSIS CONSTRUCTIONS, not translation units: the pass
// manager does not preserve analyses across passes, so the two liveness
// consumers enabled below (cir-move-opt, cir-refcount-opt) each build it once
// and one rejected function counts 2. Only those two passes are enabled, to
// keep both tallies tight: the PTA pins below would read 5 with all five of
// its consumers on.
//
// Case plan: (1) BAILOUT pins the op-count surrender and its coupling to the
// PTA verdict on the same function; (2) MANYFUNCS pins per-function scope;
// (3) MIXED pins that surrender is per function -- an ordinary function
// beside an oversized one still gets optimized, which is asserted BEHAVIORALLY
// (a copy -> move rewrite), not just by counter, because the counter only
// tallies what was given up; (4) TRIPWIRE isolates the live-set tripwire from
// the op-count pre-check via the PTA zeros (same walk, same limit, so a zero
// PTA function-ops count proves the op budget was NOT the one that fired).

// ============================================================================
// (1) MaxFunctionOperations: one oversized function, both analyses surrender it.
//     The PTA pins document the coupling: the same walk trips both budgets, so
//     changing one limit without the other breaks this test on purpose.
// ============================================================================

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DBAILOUT -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -emit-obj %s -o %t.bail.o
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.bail.sect %t.bail.o
// RUN: FileCheck %s --check-prefix=BAIL-AGG --input-file=%t.bail.sect

// The passes array follows the collectOptAggregates fan-out order, so
// the points-to entry precedes the live-object one.
// BAIL-AGG:      "pass": "cir-points-to-analysis"
// BAIL-AGG-NEXT: "applied": 0
// BAIL-AGG:      "reason": "NumPTABailOutFunctionOperations"
// BAIL-AGG-NEXT: "category": "addressable"
// BAIL-AGG-NEXT: "count": 2
// BAIL-AGG:      "reason": "NumPTABailOutSolverIterations"
// BAIL-AGG-NEXT: "category": "addressable"
// BAIL-AGG-NEXT: "count": 0
// BAIL-AGG:      "reason": "NumPTAPointsToSetClamped"
// BAIL-AGG-NEXT: "category": "addressable"
// BAIL-AGG-NEXT: "count": 0
// BAIL-AGG:      "pass": "cir-live-object-analysis"
// BAIL-AGG-NEXT: "applied": 0
// BAIL-AGG:      "reason": "NumLiveObjectBailedFunctions"
// BAIL-AGG-NEXT: "category": "addressable"
// BAIL-AGG-NEXT: "count": 2

// ============================================================================
// (2) MaxFunctionOperations is PER FUNCTION: a module made of many moderate
//     functions must NOT surrender, even when the module total is far over
//     budget. Same padding shape as BAILOUT, so the only variable between the
//     two cases is how the operations are distributed across functions.
// ============================================================================

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DMANYFUNCS -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -emit-obj %s -o %t.many.o
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.many.sect %t.many.o
// RUN: FileCheck %s --check-prefix=MANY-AGG --input-file=%t.many.sect

// MANY-AGG:      "pass": "cir-points-to-analysis"
// MANY-AGG-NEXT: "applied": 0
// Zero, where the module total alone would have made it 2.
// MANY-AGG:      "reason": "NumPTABailOutFunctionOperations"
// MANY-AGG-NEXT: "category": "addressable"
// MANY-AGG-NEXT: "count": 0
// MANY-AGG:      "pass": "cir-live-object-analysis"
// MANY-AGG-NEXT: "applied": 0
// MANY-AGG:      "reason": "NumLiveObjectBailedFunctions"
// MANY-AGG-NEXT: "category": "addressable"
// MANY-AGG-NEXT: "count": 0

// ============================================================================
// (3) Surrender is PER FUNCTION: an oversized function must not cost the rest
//     of its module its liveness analysis. The aggregate pins the one
//     rejection; the BEHAVE checks prove ordinary_a kept its analysis by
//     showing a copy -> move rewrite in it (isLastUse hard-gates that
//     rewrite, so a conversion is proof the analysis ran there -- a
//     module-wide surrender would have killed it). The oversized half is
//     overdetermined -- PTA surrendered that function too, so its
//     non-conversion cannot be attributed to either analysis alone -- and is
//     pinned only to document the end-to-end behavior.
// ============================================================================

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DMIXED -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -emit-obj %s -o %t.mixed.o
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.mixed.sect %t.mixed.o
// RUN: FileCheck %s --check-prefix=MIXED-AGG --input-file=%t.mixed.sect

// One rejected function per analysis construction on each analysis.
// MIXED-AGG:      "pass": "cir-points-to-analysis"
// MIXED-AGG-NEXT: "applied": 0
// MIXED-AGG:      "reason": "NumPTABailOutFunctionOperations"
// MIXED-AGG-NEXT: "category": "addressable"
// MIXED-AGG-NEXT: "count": 2
// MIXED-AGG:      "pass": "cir-live-object-analysis"
// MIXED-AGG-NEXT: "applied": 0
// MIXED-AGG:      "reason": "NumLiveObjectBailedFunctions"
// MIXED-AGG-NEXT: "category": "addressable"
// MIXED-AGG-NEXT: "count": 2

// The behavioral half runs WITHOUT evaluate-only (evaluate-only never
// mutates) and inspects the CIR after cir-move-opt.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DMIXED -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-move-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=BEHAVE

// BEHAVE-LABEL: cir.func {{.*}}@_Z9oversizedv()
// The copy survives: the function was surrendered (by both analyses).
// BEHAVE:         cir.call @_ZN1AaSERKS_(
// BEHAVE-NOT:     cir.call @_ZN1AaSEOS_(
// BEHAVE:       cir.return
// BEHAVE-LABEL: cir.func {{.*}}@_Z10ordinary_av()
// The copy converts: this function kept its liveness analysis.
// BEHAVE:         cir.call @_ZN1AaSEOS_(
// BEHAVE-NOT:     cir.call @_ZN1AaSERKS_(
// BEHAVE:       cir.return

// ============================================================================
// (4) MaxLiveSetSize: 1100 simultaneously live objects in a function the
//     op-count pre-check passes, so the ONLY budget that can fire is the
//     tripwire. The PTA zeros are the load-bearing pins: PTA's per-function
//     walk counts the same ops against the same 5000 limit, so a zero
//     function-operations count proves the op budget did not fire -- and the
//     single LiveObject counter cannot say which budget fired, only that one
//     did. Together they isolate the tripwire. (Volatile, so the loads are
//     side effects no pass may delete before the analysis sees them; no
//     addresses are taken anywhere, so PTA has nothing to solve.)
// ============================================================================

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DTRIPWIRE -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -emit-obj %s -o %t.trip.o
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.trip.sect %t.trip.o
// RUN: FileCheck %s --check-prefix=TRIP-AGG --input-file=%t.trip.sect

// TRIP-AGG:      "pass": "cir-points-to-analysis"
// TRIP-AGG-NEXT: "applied": 0
// TRIP-AGG:      "reason": "NumPTABailOutFunctionOperations"
// TRIP-AGG-NEXT: "category": "addressable"
// TRIP-AGG-NEXT: "count": 0
// TRIP-AGG:      "reason": "NumPTABailOutSolverIterations"
// TRIP-AGG-NEXT: "category": "addressable"
// TRIP-AGG-NEXT: "count": 0
// TRIP-AGG:      "reason": "NumPTAPointsToSetClamped"
// TRIP-AGG-NEXT: "category": "addressable"
// TRIP-AGG-NEXT: "count": 0
// TRIP-AGG:      "pass": "cir-live-object-analysis"
// TRIP-AGG-NEXT: "applied": 0
// TRIP-AGG:      "reason": "NumLiveObjectBailedFunctions"
// TRIP-AGG-NEXT: "category": "addressable"
// TRIP-AGG-NEXT: "count": 2

#ifdef BAILOUT

// Cross MaxFunctionOperations with statements that have no pointers in them
// at all, so the only thing either analysis can be reacting to is the size
// of the function.
#define PAD1 { volatile int pad = 1; (void)pad; }
#define PAD10 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1
#define PAD100 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10
#define PAD1000 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100

void big() { PAD1000 PAD1000 }

#endif // BAILOUT

#ifdef MANYFUNCS

// Many moderate functions. Each carries 100 padding statements -- far under
// MaxFunctionOperations -- while 60 of them put the MODULE total well over it.
#define PAD1 { volatile int pad = 1; (void)pad; }
#define PAD10 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1
#define PAD100 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10

#define MODERATE_FN(n) void moderate##n() { PAD100 }
#define TEN_FNS(b)                                                             \
  MODERATE_FN(b##0)                                                            \
  MODERATE_FN(b##1)                                                            \
  MODERATE_FN(b##2)                                                            \
  MODERATE_FN(b##3)                                                            \
  MODERATE_FN(b##4)                                                            \
  MODERATE_FN(b##5)                                                            \
  MODERATE_FN(b##6)                                                            \
  MODERATE_FN(b##7)                                                            \
  MODERATE_FN(b##8)                                                            \
  MODERATE_FN(b##9)

TEN_FNS(0) TEN_FNS(1) TEN_FNS(2) TEN_FNS(3) TEN_FNS(4) TEN_FNS(5)

#endif // MANYFUNCS

#ifdef MIXED

#define PAD1 { volatile int pad = 1; (void)pad; }
#define PAD10 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1
#define PAD100 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10
#define PAD1000 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100

// Same shape as the positive move-opt conversion (IncubatorTests move-opt.cpp
// test_assign): defaulted special members, assignments defined out of line so
// both are present in the module for the pass to resolve the move against.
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

void oversized() { // rejected by both per-function budgets
  PAD1000 PAD1000
  A a, b;
  b = a; // must NOT convert
}

void ordinary_a() { // must keep its analysis: the copy converts
  A a, b;
  b = a;
}

void ordinary_b() { PAD100 } // must keep its analysis

#endif // MIXED

#ifdef TRIPWIRE

// 1100 distinct volatile locals, all defined before all used, so every one
// of them is live at the first use -- past MaxLiveSetSize (1024) -- while
// the function stays well under MaxFunctionOperations.
#define LIVE1(n) volatile int v##n;
#define LIVE10(b)                                                              \
  LIVE1(b##0) LIVE1(b##1) LIVE1(b##2) LIVE1(b##3) LIVE1(b##4) LIVE1(b##5)       \
  LIVE1(b##6) LIVE1(b##7) LIVE1(b##8) LIVE1(b##9)
#define LIVE100(c)                                                             \
  LIVE10(c##0) LIVE10(c##1) LIVE10(c##2) LIVE10(c##3) LIVE10(c##4)              \
  LIVE10(c##5) LIVE10(c##6) LIVE10(c##7) LIVE10(c##8) LIVE10(c##9)
#define USE1(n) (void)v##n;
#define USE10(b)                                                               \
  USE1(b##0) USE1(b##1) USE1(b##2) USE1(b##3) USE1(b##4) USE1(b##5)             \
  USE1(b##6) USE1(b##7) USE1(b##8) USE1(b##9)
#define USE100(c)                                                              \
  USE10(c##0) USE10(c##1) USE10(c##2) USE10(c##3) USE10(c##4)                   \
  USE10(c##5) USE10(c##6) USE10(c##7) USE10(c##8) USE10(c##9)

void trip() {
  LIVE100(0) LIVE100(1) LIVE100(2) LIVE100(3) LIVE100(4) LIVE100(5) LIVE100(6)
      LIVE100(7) LIVE100(8) LIVE100(9) LIVE100(A)
  USE100(0) USE100(1) USE100(2) USE100(3) USE100(4) USE100(5) USE100(6)
      USE100(7) USE100(8) USE100(9) USE100(A)
}

#endif // TRIPWIRE
