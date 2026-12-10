// Verify the dead-moved-from-dtor ViaLoad sub-histogram.
// The #1 DMDT blocker -- move source is a loaded
// reference/pointer (findAllocaRoot terminates at a cir.load) -- is split along
// TWO orthogonal, behavior-neutral dimensions:
//
//   Dimension A (static shape of the loaded slot):
//     * RefLocal  -- `!cir.ptr` local alloca, single binding store rooted at a
//                    LOCAL alloca (per-TU liftable). Addressable.
//     * RefParam  -- the reference traces to a function parameter spill
//                    (caller-provided, per-TU dead-end). Fundamental.
//   Dimension B (READ-ONLY Andersen PTA resolvability of the loaded pointer):
//     * [pta:singleton-local] -- PTA resolves to exactly one non-escaped local
//                    alloca (Option A would fire).
//     * [pta:unresolvable]    -- multiple / escaped / unknown(top).
//
// A direct-load move source (no intervening get_member, which would instead be
// classified as SubobjectOfNonLocal) is produced by moving through a reference
// via `static_cast<T&&>` (a declared-only std::move would be a CALL result, i.e.
// the ViaCallResult bucket, not ViaLoad).
//
// NOTE on the PTA dimension: the Andersen analysis models a move constructor
// whose body keeps no address of its source as a non-escaping move, but a
// *destructor* call escapes its object. So a type
// with a non-trivial move ctor but a TRIVIAL destructor (Ref, below) keeps the
// moved-from local non-escaped -> PTA resolves it to a singleton local. A type
// with a real destructor (Widget, elsewhere) is escaped by its own dtor call ->
// [pta:unresolvable] even for a local. This is the key measurement signal for
// whether the existing PTA (Option A) can capture the ViaLoad bucket.
//
// RUN: %clang -fclangir -fclangir-dead-moved-from-dtor \
// RUN:   -fclangir-emit-pass-remarks -Rpass-missed=cir-dead-moved-from-dtor \
// RUN:   -std=c++17 -emit-cir -S %s -o /dev/null 2>&1 | FileCheck %s
//
// The same census with the points-to analysis built lazily, one function at a
// time (PerFunction): every verdict is about one function's objects.
// RUN: %clang -fclangir -fclangir-dead-moved-from-dtor \
// RUN:   -fclangir-opt-knobs=%S/Inputs/opt-knobs-per-function.json \
// RUN:   -fclangir-emit-pass-remarks -Rpass-missed=cir-dead-moved-from-dtor \
// RUN:   -std=c++17 -emit-cir -S %s -o /dev/null 2>&1 | FileCheck %s
//
// The -print-stats counter dump needs an asserts build; run the counter checks
// only there.
// RUN: %if asserts %{ %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 \
// RUN:   -fclangir -fclangir-dead-moved-from-dtor -print-stats \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS %}

// Non-trivial move ctor + TRIVIAL (implicit) destructor: a moved-from local of
// this type is not escaped by a dtor call, so PTA can resolve it.
// The move constructor is defined: one with no body here could keep its
// source's address, and the source would escape. Its complete-object variant
// forwarding to the base-object one is a third move from a loaded pointer,
// a parameter's.
struct Ref {
  Ref() {}
  Ref(Ref &&o) : data(o.data) {}
  int data;
};

// Real destructor: its dtor call escapes the object in the Andersen analysis.
struct Widget {
  Widget() {}
  Widget(Widget &&);
  ~Widget();
  int data;
};

// (A) RefLocal + PTA singleton-local: `r` is a reference bound once to the local
// `a`; the move source is a direct load of the reference slot whose single
// binding store roots at the local alloca `a`, and PTA resolves the loaded
// pointer to exactly {a} (Ref has a trivial dtor, so `a` never escapes).
void via_load_ref_local_singleton() {
  Ref a;
  Ref &r = a;
  Ref b(static_cast<Ref &&>(r));
}

// (B) RefParam + PTA unresolvable: `r` is a `Widget&&` function parameter; the
// move source is a direct load of the parameter spill slot (caller-provided,
// PTA resolves to unknown/top).
void via_load_ref_param(Widget &&r) {
  Widget b(static_cast<Widget &&>(r));
}

// (A) reference-local, single binding, PTA singleton -> addressable.
// CHECK-DAG: remark: {{.*}}move source is a loaded reference/pointer{{.*}}reference local bound to a local alloca{{.*}}{{\[}}pta:singleton-local{{\]}}{{.*}}{{\[}}addressable{{\]}}{{.*}}-Rpass-missed=cir-dead-moved-from-dtor

// (B) reference-parameter spill, PTA unresolvable -> fundamental.
// CHECK-DAG: remark: {{.*}}move source is a loaded reference/pointer{{.*}}reference parameter / function-argument spill{{.*}}{{\[}}pta:unresolvable{{\]}}{{.*}}{{\[}}fundamental{{\]}}{{.*}}-Rpass-missed=cir-dead-moved-from-dtor

// Counters: parent ViaLoad == 3, one RefLocal + two RefParam (Sum shape == 3),
// one PtaSingletonLocal + two PtaUnresolvable (Sum pta == 3). The second
// RefParam is Ref's constructor forwarding. Behavior-neutral.
// STATS-DAG: {{^ *}}3 cir-dead-moved-from-dtor {{.*}}move source is a loaded pointer
// STATS-DAG: {{^ *}}1 cir-dead-moved-from-dtor {{.*}}single binding store rooted at a LOCAL alloca
// STATS-DAG: {{^ *}}2 cir-dead-moved-from-dtor {{.*}}traces to a FuncOp parameter
// STATS-DAG: {{^ *}}1 cir-dead-moved-from-dtor {{.*}}exactly one non-escaped local alloca
// STATS-DAG: {{^ *}}2 cir-dead-moved-from-dtor {{.*}}multiple / escaped / unknown
