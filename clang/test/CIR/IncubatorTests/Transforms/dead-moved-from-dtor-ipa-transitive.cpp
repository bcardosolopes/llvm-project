// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-dead-moved-from-dtor %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s

// Tests for V2 transitive callee summaries in the interprocedural
// dead-moved-from-dtor pass.
//
// V1 only recognized "callee always moves param i" if the callee directly
// invoked a move-ctor on the param. V2 extends this by looking up the
// summary of every called function: if the param is forwarded to another
// callee whose corresponding parameter is itself "always moved", treat the
// forwarding call as a guaranteed-moving consume.
//
// Recursion guard: when computing summary X requires summary Y and Y is
// currently being computed, the recursive call returns the conservative
// empty summary. This breaks mutual recursion cycles and keeps the
// analysis sound (no false positives).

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

struct WidgetStore {
  WidgetStore() {}
  ~WidgetStore();
  void consume(Widget &&w);   // member function — by-rvalue-ref param
};

void sink(Widget w);                 // by-value sink — moves at call site
void use(Widget &w);
void observe(Widget *p);

// Storage used to anchor moves so the analysis sees a real consume point
// at the bottom of every chain.
WidgetStore &storage();

// =====================================================================
// Positive case: 2-deep forwarding chain.
//
//   inner_sink: directly move-consumes its rvalue-ref parameter via
//               sink(Widget) (by-value, hence move-ctor at the call).
//   outer_sink: forwards its rvalue-ref parameter to inner_sink. V1 saw
//               only an "unrecognized call use" and rejected; V2 looks
//               up inner_sink's summary, sees alwaysMovedParams[0]=true,
//               and treats the call as a guaranteed-moving consume.
//
// Caller test_chain2: dtor of `a` is elided after the call to
// outer_sink(...) because outer_sink is now also "always moves param 0".
// =====================================================================

void chain2_inner(Widget &&w) {
  sink(static_cast<Widget &&>(w));
}

void chain2_outer(Widget &&w) {
  chain2_inner(static_cast<Widget &&>(w));
}

void test_chain2() {
  // CHECK-LABEL: cir.func {{.*}}test_chain2
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(
  // CHECK: cir.return
  Widget a;
  chain2_outer(static_cast<Widget &&>(a));
}

// =====================================================================
// Positive case: 3-deep forwarding chain (a -> b -> c -> sink).
// =====================================================================

void chain3_c(Widget &&w) {
  sink(static_cast<Widget &&>(w));
}

void chain3_b(Widget &&w) {
  chain3_c(static_cast<Widget &&>(w));
}

void chain3_a(Widget &&w) {
  chain3_b(static_cast<Widget &&>(w));
}

void test_chain3() {
  // CHECK-LABEL: cir.func {{.*}}test_chain3
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(
  // CHECK: cir.return
  Widget a;
  chain3_a(static_cast<Widget &&>(a));
}

// =====================================================================
// Positive case: forwarding through both lvalue-ref-to-rvalue-ref
// (std::move) and rvalue-ref-to-rvalue-ref. The intermediate function
// uses std::move on its rvalue-ref param, then the inner sink moves it.
// CIR materializes both forms identically (the param slot holds a
// pointer to T; std::move just yields the same pointer typed as T&&).
// =====================================================================

void fwd_via_move_inner(Widget &&w) {
  sink(static_cast<Widget &&>(w));
}

void fwd_via_move_outer(Widget &&w) {
  // Same semantics as static_cast<Widget&&> — both produce the param pointer.
  fwd_via_move_inner(std::move(w));
}

void test_fwd_via_move() {
  // CHECK-LABEL: cir.func {{.*}}test_fwd_via_move
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(
  // CHECK: cir.return
  Widget a;
  fwd_via_move_outer(static_cast<Widget &&>(a));
}

// =====================================================================
// Negative case: chain breaks because middle function stores the param
// instead of moving it. The "store" makes the address escape, so the
// middle function's summary says alwaysMovedParams[0] = false. Hence
// the outer caller cannot transitively elide its dtor.
// =====================================================================

void broken_inner(Widget &&w) {
  sink(static_cast<Widget &&>(w));
}

// This middle function escapes the address before forwarding; it will
// fail isParamAlwaysMoved due to the observe() use that the analysis
// can't prove benign. So broken_outer cannot transitively elide either.
void broken_middle(Widget &&w) {
  observe(&w);                                  // address escapes
  broken_inner(static_cast<Widget &&>(w));
}

void broken_outer(Widget &&w) {
  broken_middle(static_cast<Widget &&>(w));
}

void test_chain_broken() {
  // CHECK-LABEL: cir.func {{.*}}test_chain_broken
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  broken_outer(static_cast<Widget &&>(a));
}

// =====================================================================
// Negative case: mutual recursion. Each function only "moves" its param
// by forwarding to the other. With recursion guard, summary lookup
// during cycle resolution returns the conservative empty summary; the
// call-use is then treated as an unrecognized escape and both
// functions get alwaysMovedParams[0] = false.
//
// Critically: the analysis must not infinite-loop, and must not falsely
// claim either function "always moves" its param.
// =====================================================================

void mutual_b(Widget &&w);

void mutual_a(Widget &&w) {
  mutual_b(static_cast<Widget &&>(w));
}

void mutual_b(Widget &&w) {
  mutual_a(static_cast<Widget &&>(w));
}

void test_mutual_recursion() {
  // CHECK-LABEL: cir.func {{.*}}test_mutual_recursion
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  mutual_a(static_cast<Widget &&>(a));
}

// =====================================================================
// Edge case: forwarding through a member function. Here the consume site
// inside chain_member_outer is a member-function call — operand 0 is the
// `this` pointer (storage), operand 1 is the forwarded param.
//
// member_consume's parameter w (operand 1, since operand 0 is `this`) is
// itself "always moved" if its body sinks via a move-ctor. We simulate
// that by having member_consume forward to sink(Widget) by value — the
// implicit move-ctor of the temp at the call site is the consume.
//
// Then chain_member_outer transitively forwards to member_consume — V2
// must look up member_consume's summary and recognize operand 1 as the
// param-pointer position to consult.
// =====================================================================

// Provide an out-of-line definition so the body is visible to the
// analysis. (Member functions defined out-of-line still receive a
// `this` parameter as operand 0 in CIR.)
void WidgetStore::consume(Widget &&w) {
  sink(static_cast<Widget &&>(w));
}

void chain_member_outer(Widget &&w) {
  storage().consume(static_cast<Widget &&>(w));
}

void test_chain_member() {
  // CHECK-LABEL: cir.func {{.*}}test_chain_member
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev({{%[0-9]+}})
  // CHECK: cir.return
  Widget a;
  chain_member_outer(static_cast<Widget &&>(a));
}
