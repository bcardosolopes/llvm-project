// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -fcxx-exceptions -fexceptions -std=c++17 \
// RUN:   -emit-cir %s -o - | FileCheck %s

// V2 IPA stress — no-crash gate: CATEGORY 6: Stress on the transitive analysis
//
// Split out of IncubatorTests/Transforms/dead-moved-from-dtor-ipa-stress.cpp.
// The pass is superlinear in whole-file size: the six categories cost 190s as one
// file and 3.3s as six, for identical coverage.
//
// It asserts that the pass does not crash, and the CHECK lines at the end
// that every destructor call stays: Widget's move constructor has no body
// here, so the moved-from state is unknowable and the no-op proof rejects
// every candidate, the summary-driven ones included.


namespace std {
template <typename T> struct remove_reference       { typedef T type; };
template <typename T> struct remove_reference<T &>  { typedef T type; };
template <typename T> struct remove_reference<T &&> { typedef T type; };
template <typename T>
typename remove_reference<T>::type &&move(T &&t) noexcept;
} // namespace std

struct Widget {
  Widget();
  Widget(Widget &&);
  Widget(const Widget &) = default;
  ~Widget();
  int data;
};

void sink(Widget w);
void sink_a(Widget w);
void sink_b(Widget w);
void use(Widget &w);
void observe(Widget *p);
extern bool g_cond;
extern int g_int;

// =====================================================================
// CATEGORY 6: Stress on the transitive analysis
// =====================================================================

void cat6_recursive_self(Widget &&m, int depth) {
  if (depth > 0) {
    cat6_recursive_self(static_cast<Widget &&>(m), depth - 1);
    return;
  }
  sink(static_cast<Widget &&>(m));
}

void test_cat6_recursive_self() {
  // OBSERVED: terminates (recursion guard works); rejects via
  // conservative empty summary.
  Widget a;
  cat6_recursive_self(static_cast<Widget &&>(a), 3);
}

void cat6_mutual_a(Widget &&m, int depth);
void cat6_mutual_b(Widget &&m, int depth);

void cat6_mutual_a(Widget &&m, int depth) {
  if (depth > 0) {
    cat6_mutual_b(static_cast<Widget &&>(m), depth - 1);
    return;
  }
  sink(static_cast<Widget &&>(m));
}

void cat6_mutual_b(Widget &&m, int depth) {
  if (depth > 0) {
    cat6_mutual_a(static_cast<Widget &&>(m), depth - 1);
    return;
  }
  sink(static_cast<Widget &&>(m));
}

void test_cat6_mutual_recursion() {
  // OBSERVED: terminates; conservative reject due to recursion guard.
  Widget a;
  cat6_mutual_a(static_cast<Widget &&>(a), 4);
}

// 5-deep call chain. Each level forwards. Should propagate the
// summary transitively without blowing recursion limits.
void cat6_chain_5(Widget &&m) { sink(static_cast<Widget &&>(m)); }
void cat6_chain_4(Widget &&m) { cat6_chain_5(static_cast<Widget &&>(m)); }
void cat6_chain_3(Widget &&m) { cat6_chain_4(static_cast<Widget &&>(m)); }
void cat6_chain_2(Widget &&m) { cat6_chain_3(static_cast<Widget &&>(m)); }
void cat6_chain_1(Widget &&m) { cat6_chain_2(static_cast<Widget &&>(m)); }

void test_cat6_chain5() {
  // EXPECT: normal-exit dtor eliminated (transitive summary OK).
  // OBSERVED: normal-exit dtor eliminated (correct).
  // P0-BUG (same root cause as cat1_throw_between_moves): the
  // cleanup-region dtor is ALSO eliminated. If `cat6_chain_1`'s body
  // had any throw on a path that doesn't move (it doesn't here, but
  // the IPA can't tell), the unwind would leak.
  Widget a;
  cat6_chain_1(static_cast<Widget &&>(a));
}

// Diamond: A calls B and C, both call D.
void cat6_diamond_d(Widget &&m) { sink(static_cast<Widget &&>(m)); }
void cat6_diamond_b(Widget &&m) { cat6_diamond_d(static_cast<Widget &&>(m)); }
void cat6_diamond_c(Widget &&m) { cat6_diamond_d(static_cast<Widget &&>(m)); }
void cat6_diamond_a(Widget &&m) {
  if (g_cond)
    cat6_diamond_b(static_cast<Widget &&>(m));
  else
    cat6_diamond_c(static_cast<Widget &&>(m));
}

void test_cat6_diamond() {
  // EXPECT: normal-exit dtor eliminated (every branch transitively
  // moves). OBSERVED: eliminated. (cleanup-region issue same as above.)
  Widget a;
  cat6_diamond_a(static_cast<Widget &&>(a));
}

// Diamond where one branch does NOT move.
void cat6_diamond_nomove(Widget &&m) { use(m); }
void cat6_diamond_a_partial(Widget &&m) {
  if (g_cond)
    cat6_diamond_b(static_cast<Widget &&>(m));
  else
    cat6_diamond_nomove(static_cast<Widget &&>(m));
}

void test_cat6_diamond_partial() {
  // EXPECT: dtor preserved. OBSERVED: preserved (correct).
  Widget a;
  cat6_diamond_a_partial(static_cast<Widget &&>(a));
}

// STRESS: function makes an indirect call (function pointer). The
// move into the indirect call's by-value parameter is a real move-ctor
// at the call site, so the IPA does see "param 0 always moved".
// This is OK from a correctness angle when the pointer target is
// itself a normal-returning function.
typedef void (*WSink)(Widget);

void cat6_callback_user(Widget &&m, WSink cb) {
  cb(static_cast<Widget &&>(m));
}

void test_cat6_callback() {
  // EXPECT: eliminated. OBSERVED: eliminated.
  // (Not actually a bug — the by-value-param materialization runs the
  // move-ctor, which IS a direct call the analysis sees.)
  Widget a;
  cat6_callback_user(static_cast<Widget &&>(a), &sink_a);
}

// =====================================================================
// CATEGORY 7: Devirt-adjacent edge cases (no-crash gate)
// =====================================================================

struct Functor {
  int operator()() const { return 1; }
  int operator()(int x) const { return x; }
};

void cat7_callable_functor() {
  Functor f;
  Widget a;
  sink(static_cast<Widget &&>(a));
  (void)f();
}

// STRESS: lambda that captures *this (by value) — devirt's field-
// naming heuristics might mishandle captures of `this`.
struct Holder {
  int value = 42;
  void run();
};

void Holder::run() {
  auto lam = [*this]() { return value; };
  Widget a;
  sink(static_cast<Widget &&>(a));
  (void)lam();
}

// =====================================================================
// EXTRA: post-move throw — moved-then-throw is OK to elide because
// the unwind dtor would observe an already-moved-from object.
// =====================================================================
void cat_extra_move_then_throw(Widget &&m) {
  sink(static_cast<Widget &&>(m));
  if (g_cond)
    throw 1;
}

void test_cat_extra_move_then_throw() {
  // EXPECT: cleanup dtor and normal-exit dtor both eliminable
  // (moved-from is no-op). OBSERVED: both eliminated. This is the
  // ONLY case where the cleanup-region elimination is sound, and the
  // pass gets it right by accident — same code path as the unsound
  // cases above.
  Widget a;
  cat_extra_move_then_throw(static_cast<Widget &&>(a));
}

// =====================================================================
// EXTRA: nested cir.scope with move on the inside
// =====================================================================
void cat_extra_nested_scope(Widget &&m) {
  {
    {
      {
        sink(static_cast<Widget &&>(m));
      }
    }
  }
}

void test_cat_extra_nested_scope() {
  // EXPECT: eliminated (nested cir.scope unconditional path).
  // OBSERVED: eliminated.
  Widget a;
  cat_extra_nested_scope(static_cast<Widget &&>(a));
}

// Destructor calls left in each function, in output order.
// CHECK-LABEL: cir.func{{.*}} @_Z19cat6_recursive_selfO6Widgeti(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z24test_cat6_recursive_selfv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z13cat6_mutual_aO6Widgeti(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z13cat6_mutual_bO6Widgeti(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z26test_cat6_mutual_recursionv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z12cat6_chain_5O6Widget(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z12cat6_chain_4O6Widget(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z12cat6_chain_3O6Widget(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z12cat6_chain_2O6Widget(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z12cat6_chain_1O6Widget(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z16test_cat6_chain5v(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z14cat6_diamond_dO6Widget(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z14cat6_diamond_bO6Widget(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z14cat6_diamond_cO6Widget(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z14cat6_diamond_aO6Widget(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z17test_cat6_diamondv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z19cat6_diamond_nomoveO6Widget(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z22cat6_diamond_a_partialO6Widget(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z25test_cat6_diamond_partialv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z18cat6_callback_userO6WidgetPFvS_E(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z18test_cat6_callbackv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZNK7FunctorclEv(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z21cat7_callable_functorv(
// CHECK-COUNT-4: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZZN6Holder3runEvENK3$_0clEv(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZN6Holder3runEv(
// CHECK-COUNT-4: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z25cat_extra_move_then_throwO6Widget(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z30test_cat_extra_move_then_throwv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z22cat_extra_nested_scopeO6Widget(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z27test_cat_extra_nested_scopev(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
