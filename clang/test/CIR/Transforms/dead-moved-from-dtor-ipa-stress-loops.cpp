// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -fcxx-exceptions -fexceptions -std=c++17 \
// RUN:   -emit-cir %s -o - | FileCheck %s

// V2 IPA stress — no-crash gate: CATEGORY 2: Loops and complex control flow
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
// CATEGORY 2: Loops and complex control flow
// =====================================================================

// STRESS: move inside a loop body. Each iteration moves the SAME
// alloca (the function's local). After the first iteration, source is
// already moved-from.
// EXPECT: caller dtor preserved.
// OBSERVED: dtor preserved (correct).
void cat2_loop_body_move(Widget &&m) {
  for (int i = 0; i < 3; ++i) {
    sink(static_cast<Widget &&>(m));
  }
}

void test_cat2_loop_body_move() {
  Widget a;
  cat2_loop_body_move(static_cast<Widget &&>(a));
}

// STRESS: move at end of function, AFTER a loop that doesn't touch
// the param. The move dominates the only normal exit unconditionally.
// EXPECT: caller dtor eliminated.
// OBSERVED: eliminated (correct).
void cat2_move_after_loop(Widget &&m) {
  for (int i = 0; i < 3; ++i) {
    sink(Widget());
  }
  sink(static_cast<Widget &&>(m));
}

void test_cat2_move_after_loop() {
  Widget a;
  cat2_move_after_loop(static_cast<Widget &&>(a));
}

// STRESS: early-return loop where one return path doesn't move.
// EXPECT: reject.
// OBSERVED: rejected (correct).
void cat2_loop_with_break_no_move(Widget &&m) {
  for (int i = 0; i < 10; ++i) {
    if (i == g_int) return; // exit without moving
    if (i == g_int + 1) {
      sink(static_cast<Widget &&>(m));
      return;
    }
  }
}

void test_cat2_loop_with_break_no_move() {
  Widget a;
  cat2_loop_with_break_no_move(static_cast<Widget &&>(a));
}

// STRESS: do/while with move at the bottom — guaranteed at least one
// execution at the language level. The pass currently treats do-while
// as not-guaranteed (P2-NFN candidate).
// EXPECT: reject. OBSERVED: rejected.
void cat2_do_while_move(Widget &&m) {
  do {
    sink(static_cast<Widget &&>(m));
  } while (false);
}

void test_cat2_do_while_move() {
  Widget a;
  cat2_do_while_move(static_cast<Widget &&>(a));
}

// STRESS: switch lacking default — V2 should reject.
// EXPECT: reject. OBSERVED: rejected (correct).
void cat2_switch_no_default(Widget &&m, int sel) {
  switch (sel) {
  case 0: sink_a(static_cast<Widget &&>(m)); break;
  case 1: sink_b(static_cast<Widget &&>(m)); break;
  }
}

void test_cat2_switch_no_default() {
  Widget a;
  cat2_switch_no_default(static_cast<Widget &&>(a), g_int);
}

// Destructor calls left in each function, in output order.
// CHECK-LABEL: cir.func{{.*}} @_Z19cat2_loop_body_moveO6Widget(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z24test_cat2_loop_body_movev(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z20cat2_move_after_loopO6Widget(
// CHECK-COUNT-4: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z25test_cat2_move_after_loopv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z28cat2_loop_with_break_no_moveO6Widget(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z33test_cat2_loop_with_break_no_movev(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z18cat2_do_while_moveO6Widget(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z23test_cat2_do_while_movev(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z22cat2_switch_no_defaultO6Widgeti(
// CHECK-COUNT-4: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z27test_cat2_switch_no_defaultv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
