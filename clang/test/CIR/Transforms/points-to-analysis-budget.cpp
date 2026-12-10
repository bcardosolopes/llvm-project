// PointsToAnalysis has three budgets -- MaxFunctionOperations,
// MaxSolverIterations and MaxPointsToSetSize -- and exceeding any of them
// silently degrades every consumer: the analysis answers "everything escapes"
// (bail-out) or "this points somewhere we did not name" (clamp), each pass
// turns that into its own per-site reject reason, and the resulting blocker
// histogram looks like a property of the code when it is a property of the
// budget. This test pins the two layers that make that visible:
//
//   AGGREGATE  the three ALWAYS_ENABLED_STATISTIC budget counters, serialized
//              into .cir_opportunity under -fclangir-opt-evaluate-only as a
//              "cir-points-to-analysis" pass entry (no `applied`: an analysis
//              transforms nothing).
//   PER-SITE   one [CIR-PASS-MISSED:<pass>] remark per consuming pass per run,
//              tagged [addressable] -- the three limits are tunable caps.
//
// and asserts they agree. The counters are read straight out of the
// TrackingStatistics, so this needs neither -print-stats nor the asserts-build
// gate that -print-stats drags in (llvm::PrintStatistics() prints "Statistics
// are disabled" on a release build). The aggregate layer works on the release
// toolchain, which is the one that matters for a budget failure nobody can
// otherwise observe.
//
// The counters tally ANALYSIS CONSTRUCTIONS, not translation units: the pass
// manager does not preserve analyses across passes, so the five points-to
// consumers enabled below each build it once and a budget failure is counted
// five times. That is the number the per-site remarks have to match, and
// pinning it here is what keeps the two layers honest about the same event.

// ============================================================================
// (1) MaxFunctionOperations: the module is too large, the analysis gives up
//     before solving anything and marks every object escaped.
// ============================================================================

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DBAILOUT -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-vector-reserve-opt \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -fclangir-emit-pass-remarks -Rpass-missed=cir-.* \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=BAIL-SITE

// One missed remark per consuming pass, each carrying the shared
// PtaBudgetExceeded category marker. The frontend handler strips the
// [CIR-PASS-MISSED:<pass>] prefix and re-attaches the pass name as the
// -Rpass-missed= flag suffix, which is what identifies the emitter here.
// Order-independent (-DAG): the five are emitted in pipeline order, and that
// order is not what this test is about.
// BAIL-SITE-DAG: remark: the points-to analysis exceeded its budget on this module and fell back to treating every object as escaped;{{.*}} [addressable] [-Rpass-missed=cir-move-opt]
// BAIL-SITE-DAG: remark: {{.*}}exceeded its budget on this module{{.*}} [addressable] [-Rpass-missed=cir-refcount-opt]
// BAIL-SITE-DAG: remark: {{.*}}exceeded its budget on this module{{.*}} [addressable] [-Rpass-missed=cir-dead-moved-from-dtor]
// BAIL-SITE-DAG: remark: {{.*}}exceeded its budget on this module{{.*}} [addressable] [-Rpass-missed=cir-vector-reserve-opt]
// BAIL-SITE-DAG: remark: {{.*}}exceeded its budget on this module{{.*}} [addressable] [-Rpass-missed=cir-make-shared-stack-promo]

// The aggregate side of the same event: five per-site remarks, five counted
// bail-outs. Nothing tripped the other two budgets -- the analysis never got
// far enough to run the solver or grow a set.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DBAILOUT -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-vector-reserve-opt \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -emit-obj %s -o %t.bail.o
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.bail.sect %t.bail.o
// RUN: FileCheck %s --check-prefix=BAIL-AGG --input-file=%t.bail.sect

// BAIL-AGG:      "pass": "cir-points-to-analysis"
// BAIL-AGG-NEXT: "applied": 0
// BAIL-AGG:      "reason": "NumPTABailOutFunctionOperations"
// BAIL-AGG-NEXT: "category": "addressable"
// BAIL-AGG-NEXT: "count": 5
// BAIL-AGG:      "reason": "NumPTABailOutSolverIterations"
// BAIL-AGG-NEXT: "category": "addressable"
// BAIL-AGG-NEXT: "count": 0
// BAIL-AGG:      "reason": "NumPTAPointsToSetClamped"
// BAIL-AGG-NEXT: "category": "addressable"
// BAIL-AGG-NEXT: "count": 0

// ============================================================================
// (2) MaxPointsToSetSize: the module is small enough to analyze, but one slot
//     collects more pointees than the budget allows and its set is collapsed.
//     A clamp is a local loss of precision, not a module-wide surrender, so it
//     is counted and it emits NO bail-out remark -- the negative below is the
//     point of this half of the test.
// ============================================================================

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DCLAMP -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-vector-reserve-opt \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -fclangir-emit-pass-remarks -Rpass-missed=cir-.* \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=CLAMP-SITE \
// RUN:   --allow-empty
// CLAMP-SITE-NOT: exceeded its budget on this module

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DCLAMP -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-vector-reserve-opt \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -emit-obj %s -o %t.clamp.o
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.clamp.sect %t.clamp.o
// RUN: FileCheck %s --check-prefix=CLAMP-AGG --input-file=%t.clamp.sect

// CLAMP-AGG:      "pass": "cir-points-to-analysis"
// CLAMP-AGG-NEXT: "applied": 0
// CLAMP-AGG:      "reason": "NumPTABailOutFunctionOperations"
// CLAMP-AGG-NEXT: "category": "addressable"
// CLAMP-AGG-NEXT: "count": 0
// CLAMP-AGG:      "reason": "NumPTABailOutSolverIterations"
// CLAMP-AGG-NEXT: "category": "addressable"
// CLAMP-AGG-NEXT: "count": 0
// One clamp of the same slot per analysis construction. The solver iteration
// count stays at zero, which is the regression guard for the clamp itself: a
// clamp that did not stick would refill the set and re-queue the slot until
// MaxSolverIterations ran out, and this line would read 5.
// CLAMP-AGG:      "reason": "NumPTAPointsToSetClamped"
// CLAMP-AGG-NEXT: "category": "addressable"
// CLAMP-AGG-NEXT: "count": 5

// ============================================================================
// (3) MaxFunctionOperations is PER FUNCTION: a module made of many moderate
//     functions must NOT bail, even when the module total is far over budget.
//
//     This is the regression guard for the scope fix. The limit used to be
//     compared against a walk of the whole analyzed operation, and the consumer
//     passes are anchored at module scope, so the module total tripped a budget
//     named for a function. A generated file in one app (78 functions,
//     largest 609 lines) hit exactly this: no function came near 5000 ops, the
//     module blew past it, and the module-wide bail-out then marked every
//     object escaped for all five consumers at once -- 7,121 rejects per pass,
//     12.5% of the app's entire addressable pile, from one file.
//
//     Case (1) above stays the positive control: ONE function over budget, and
//     it must still bail. The two together pin the scope, not just the number.
// ============================================================================

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DMANYFUNCS -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-vector-reserve-opt \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -fclangir-emit-pass-remarks -Rpass-missed=cir-.* \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=MANY-SITE \
// RUN:   --allow-empty
// MANY-SITE-NOT: exceeded its budget on this module

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DMANYFUNCS -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-vector-reserve-opt \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -emit-obj %s -o %t.many.o
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.many.sect %t.many.o
// RUN: FileCheck %s --check-prefix=MANY-AGG --input-file=%t.many.sect

// MANY-AGG:      "pass": "cir-points-to-analysis"
// MANY-AGG-NEXT: "applied": 0
// The whole point: zero, where the module total alone would have made it 5.
// MANY-AGG:      "reason": "NumPTABailOutFunctionOperations"
// MANY-AGG-NEXT: "category": "addressable"
// MANY-AGG-NEXT: "count": 0

// ============================================================================
// (4) Surrender is PER FUNCTION: an oversized function must not cost the rest
//     of its module its analysis.
//
//     Case (1) is one oversized function ALONE, which is still a module-wide
//     bail-out -- every function was rejected, so the module-wide path is the
//     same event and takes the cheap route. This case adds two ordinary
//     functions beside it. The budget rejects one function, the other two are
//     analyzed normally, and NO module-wide remark is emitted.
//
//     Before this was scoped per function, one oversized function set the
//     module-wide flag and escaped() then answered "yes" for every object in
//     the TU -- all five consumers lost every other function in the file along
//     with the one that was actually too big.
// ============================================================================

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DMIXED -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-vector-reserve-opt \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -fclangir-emit-pass-remarks -Rpass-missed=cir-.* \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=MIXED-SITE \
// RUN:   --allow-empty
// The module is NOT surrendered, so none of the five consumers reports one.
// MIXED-SITE-NOT: exceeded its budget on this module

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -DMIXED -fclangir-opt-evaluate-only \
// RUN:   -fclangir-move-opt -fclangir-refcount-opt \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-vector-reserve-opt \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -emit-obj %s -o %t.mixed.o
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.mixed.sect %t.mixed.o
// RUN: FileCheck %s --check-prefix=MIXED-AGG --input-file=%t.mixed.sect

// MIXED-AGG:      "pass": "cir-points-to-analysis"
// MIXED-AGG-NEXT: "applied": 0
// One rejected function per analysis construction -- the precision that WAS
// given up is still counted, it is just no longer charged to the whole module.
// MIXED-AGG:      "reason": "NumPTABailOutFunctionOperations"
// MIXED-AGG-NEXT: "category": "addressable"
// MIXED-AGG-NEXT: "count": 5

#ifdef BAILOUT

// Cross MaxFunctionOperations (5000 CIR ops on the module) with statements that
// have no pointers in them at all, so the only thing the analysis can be
// reacting to is the size of the module.
#define PAD1                                                                   \
  { volatile int pad = 1; (void)pad; }
#define PAD10 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1
#define PAD100 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10
#define PAD1000                                                                \
  PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100

void big() { PAD1000 PAD1000 }

#endif // BAILOUT

#ifdef CLAMP

// 101 distinct locals whose addresses all reach the same pointer slot, so the
// slot's points-to set outgrows MaxPointsToSetSize (100) by exactly one. This
// is the C++ spelling of the PointsToAnalysisTest fixture that covers the same
// budget at the API level.
#define TAKE_ADDR(n)                                                           \
  int v##n;                                                                    \
  p = &v##n;
#define TEN(b)                                                                 \
  TAKE_ADDR(b##0)                                                              \
  TAKE_ADDR(b##1)                                                              \
  TAKE_ADDR(b##2)                                                              \
  TAKE_ADDR(b##3)                                                              \
  TAKE_ADDR(b##4)                                                              \
  TAKE_ADDR(b##5)                                                              \
  TAKE_ADDR(b##6)                                                              \
  TAKE_ADDR(b##7)                                                              \
  TAKE_ADDR(b##8)                                                              \
  TAKE_ADDR(b##9)
#define HUNDRED                                                                \
  TEN(0) TEN(1) TEN(2) TEN(3) TEN(4) TEN(5) TEN(6) TEN(7) TEN(8) TEN(9)

void wide() {
  int *p = nullptr;
  HUNDRED
  TAKE_ADDR(over)
  (void)p;
}

#endif // CLAMP

#ifdef MANYFUNCS

// Many moderate functions. Each carries 100 padding statements -- far under
// MaxFunctionOperations -- while 60 of them put the MODULE total well over it.
// Same padding shape as BAILOUT above, so the only variable between the two
// cases is how the operations are distributed across functions.
#define PAD1                                                                   \
  { volatile int pad = 1; (void)pad; }
#define PAD10 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1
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

// One oversized function beside two ordinary ones. Same padding shape as
// BAILOUT, so the only variable is whether the module contains anything BUT the
// oversized function.
#define PAD1                                                                   \
  { volatile int pad = 1; (void)pad; }
#define PAD10 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1 PAD1
#define PAD100 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10 PAD10
#define PAD1000                                                                \
  PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100 PAD100

void oversized() { PAD1000 PAD1000 }   // rejected by the per-function budget
void ordinary_a() { PAD100 }           // must keep its analysis
void ordinary_b() { PAD100 }

#endif // MIXED
