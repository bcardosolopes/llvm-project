// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -fcxx-exceptions -fexceptions -std=c++17 \
// RUN:   -emit-cir %s -o - | FileCheck %s

// V2 IPA stress — no-crash gate: CATEGORY 1: Exception flow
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
// CATEGORY 1: Exception flow
// =====================================================================

// STRESS: callee with try/catch where the catch path doesn't move.
// EXPECT: caller dtor preserved (move only happens on the try path).
// OBSERVED: dtor preserved (correct).
void cat1_try_catch_no_move_in_catch(Widget &&m) {
  try {
    sink(static_cast<Widget &&>(m));
  } catch (...) {
    // catch path does NOT move m.
  }
}

void test_cat1_try_catch_no_move_in_catch() {
  Widget a;
  cat1_try_catch_no_move_in_catch(static_cast<Widget &&>(a));
}

// STRESS: callee with throwing operations BETWEEN move sites — no
// post-dominance of any single move on a path that throws without
// having moved.
//
// P0-BUG: callee summary says "always moves param 0" because every
// cir.return is dominated by a move. But the throw path (else branch)
// does NOT move m — the caller's CLEANUP-REGION DTOR is needed on
// unwind. The IPA's dtor-elim pass eliminates that cleanup-region
// dtor anyway.
//
// Observed: caller's normal-exit dtor preserved (correct), but
// cleanup-region dtor inside cir.try.cleanup is INCORRECTLY ELIMINATED.
// At runtime this would leak the Widget when the throw path is taken.
void cat1_throw_between_moves(Widget &&m) {
  if (g_cond) {
    sink_a(static_cast<Widget &&>(m));
    return;
  }
  throw 1; // unwind without moving m on this path
}

void test_cat1_throw_between_moves() {
  Widget a;
  cat1_throw_between_moves(static_cast<Widget &&>(a));
}

// STRESS: dtor of a moved-from object inside a catch handler.
// EXPECT: do not crash.
void cat1_dtor_in_catch() {
  Widget a;
  try {
    sink(static_cast<Widget &&>(a));
  } catch (...) {
    Widget b;
    (void)b;
  }
}

// Destructor calls left in each function, in output order.
// CHECK-LABEL: cir.func{{.*}} @_Z31cat1_try_catch_no_move_in_catchO6Widget(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z36test_cat1_try_catch_no_move_in_catchv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z24cat1_throw_between_movesO6Widget(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z29test_cat1_throw_between_movesv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z18cat1_dtor_in_catchv(
// CHECK-COUNT-6: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
