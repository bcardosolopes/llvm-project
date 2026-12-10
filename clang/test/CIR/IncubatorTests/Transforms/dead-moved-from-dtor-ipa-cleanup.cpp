// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fcxx-exceptions -fexceptions \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -emit-cir -clangir-verify-diagnostics %s -o /dev/null
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fcxx-exceptions -fexceptions \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-dead-moved-from-dtor %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s

// P0 safety regression test for the IPA dead-moved-from-dtor pass.
//
// The IPA "always moved" summary is computed only over normal exits
// (cir.return). When the callee can also exit via *throw* and the move
// happens only on the normal path, the unwind path leaves the parameter
// alive. The caller wraps the throwing call in
// `cir.cleanup.scope { cir.call exception ... } cleanup { ... }`, whose
// `cleanup` region runs the source object's destructor on unwind. If the pass
// elides that cleanup-region dtor, the source object leaks (or double-frees,
// depending on lowering). This test asserts the pass correctly rejects
// elimination for cleanup-region dtors while still allowing normal-flow
// eliminations.
//
// Both halves matter and they are enforced by *different* pieces of code:
//   * the cleanup-region dtor survives    -> isInCleanupRegion() guards, on
//     both the intra-procedural and the IPA elimination paths;
//   * the normal-path dtor is eliminated  -> effectivelyDominates() must be
//     willing to walk out of a cir.cleanup.scope *body* (the normal path).
// Older bases used `cir.try synthetic cleanup` here, and effectivelyDominates
// refused to cross a cir.try at all -- which made the safety half hold only by
// accident, and cost the optimization half entirely. Keep both CHECK groups.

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
  Widget(Widget &&o) : data(o.data) { o.data = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~Widget() { if (data) delete data; }
  int *data;
};

void sink(Widget w);

// =====================================================================
// Negative case (P0): callee always-moves on the normal exit path but
// can throw before moving on the error path. The caller's cleanup-region
// dtor must NOT be eliminated -- on the throw path the callee never
// executed the move, so the source object is still live.
// =====================================================================

void cond_callee(Widget &&m, bool b) {
  if (!b) throw 1;                  // unwind path: m NOT moved
  sink(static_cast<Widget &&>(m));  // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
  // normal exit: m always moved
}

void test_caller_throw_path() {
  // CHECK-LABEL: cir.func {{.*}}@_Z22test_caller_throw_pathv
  // The cleanup-region dtor must survive the IPA pass: it is the only
  // dtor that runs on the unwind path, where the callee did not move.
  // CHECK: cir.cleanup.scope {
  // CHECK:   cir.call exception @_Z11cond_calleeO6Widgetb
  // CHECK: } cleanup {
  // CHECK:   cir.call @_ZN6WidgetD1Ev
  // ... while the normal-path dtor of `a` IS eliminated: on the path where
  // cond_callee returns normally it always moved from `a`.
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev
  // CHECK: cir.return
  Widget a;
  cond_callee(static_cast<Widget &&>(a), true);
} // expected-remark {{dead-moved-from-dtor: rejected: dtor in different region from guaranteed-move call (cleanup-region safety)}}
// expected-remark@-1 {{eliminated dead moved-from destructor (IPA)}}

// =====================================================================
// Positive control: same caller pattern, but the callee unconditionally
// returns (no throw, no conditional move). The IPA still wraps the call
// in cir.try if exceptions are enabled (the callee could in principle
// throw from sink) and a cleanup-region dtor is still installed. We
// assert the cleanup-region dtor is NOT eliminated even here -- the
// pass cannot tell from the summary alone whether the unwind path
// observed a move.
// =====================================================================

void always_move(Widget &&m) {
  sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
}

void test_caller_always_move() {
  // CHECK-LABEL: cir.func {{.*}}@_Z23test_caller_always_movev
  // Cleanup-region dtor must remain.
  // CHECK: cir.cleanup.scope {
  // CHECK:   cir.call exception @_Z11always_moveO6Widget
  // CHECK: } cleanup {
  // CHECK:   cir.call @_ZN6WidgetD1Ev
  // Normal-path dtor eliminated, as above.
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev
  // CHECK: cir.return
  Widget a;
  always_move(static_cast<Widget &&>(a));
} // expected-remark {{dead-moved-from-dtor: rejected: dtor in different region from guaranteed-move call (cleanup-region safety)}}
// expected-remark@-1 {{eliminated dead moved-from destructor (IPA)}}
