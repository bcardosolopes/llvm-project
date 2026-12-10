// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -emit-cir -clangir-verify-diagnostics %s -o /dev/null
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-dead-moved-from-dtor %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s

// Tests for the V1 interprocedural dead moved-from destructor elimination.
//
// The IPA recognizes the cross-function pattern where a callee takes a
// rvalue-reference (or by-pointer) parameter and *always* consumes it via
// a move-ctor on every exit path. In that case, the caller's destructor
// of the source object is provably a no-op (moved-from) and can be elided.
//
//   void caller() {
//     T obj;
//     callee(std::move(obj));   // intra-procedural cannot see the move
//   }                            // <- IPA elides this dtor
//
//   void callee(T&& m) {
//     // ... uses of m ...
//     other_thing(std::move(m));   // unconditional move on every exit
//   }
//
// The IPA computes a per-function summary "alwaysMovedParams[i]" and uses
// it at call sites to elide the caller-side destructor.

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
  Widget(const Widget &) = default;
  ~Widget() { if (data) delete data; }
  int *data;
};

void sink(Widget w);
void use(Widget &w);

// =====================================================================
// Positive case: callee takes Widget&& and always consumes it via a
// move-ctor (sink takes Widget by value -> move-ctor at the call site
// inside the callee). The caller's source has its destructor elided
// thanks to the IPA summary.
// =====================================================================

void rref_always_moves(Widget &&m) {
  sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
}

void test_caller_rref_always() {
  // CHECK-LABEL: cir.func {{.*}}test_caller_rref_always
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(%0)
  Widget a;
  rref_always_moves(static_cast<Widget &&>(a));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor (IPA)}}

// =====================================================================
// Negative case: callee conditionally moves the rvalue ref parameter
// (one branch moves, the other doesn't). IPA must reject — false
// positives here would cause double-free at runtime.
// =====================================================================

void rref_maybe_moves(Widget &&m, bool cond) {
  if (cond)
    sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
  // Else path leaves m intact -- caller's source must still be destroyed.
}

void test_caller_rref_cond(bool b) {
  // CHECK-LABEL: cir.func {{.*}}test_caller_rref_cond
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  rref_maybe_moves(static_cast<Widget &&>(a), b);
}

// =====================================================================
// Negative case: callee uses the parameter without ever moving it.
// =====================================================================

void rref_no_move(Widget &&m) {
  use(m);
  // No move at all.
}

void test_caller_rref_no_move() {
  // CHECK-LABEL: cir.func {{.*}}test_caller_rref_no_move
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  rref_no_move(static_cast<Widget &&>(a));
}

// =====================================================================
// Negative case: the parameter escapes (caller takes its address and
// passes it on). The IPA still can't fire because, even though the
// callee moves, the address may have been observed elsewhere — but in
// this test we exercise the simpler condition: the parameter is moved
// only after escaping to another function call as a non-source operand,
// which the analysis rejects.
// =====================================================================

void observe(Widget *p);

void rref_escapes_then_moves(Widget &&m) {
  observe(&m);
  sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
}

void test_caller_rref_escape_then_move() {
  // CHECK-LABEL: cir.func {{.*}}test_caller_rref_escape_then_move
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  rref_escapes_then_moves(static_cast<Widget &&>(a));
}

// =====================================================================
// V2 multi-exit support: each exit path has its own move site. V1
// rejected because there were multiple distinct move-ctor sites; V2
// accepts because every exit is reached only via paths that go through
// a move site (i.e. each exit is post-dominated by some move).
// =====================================================================

void sink_a(Widget w);
void sink_b(Widget w);
void sink_c(Widget w);

// Two exits, each with its own move.
void multi_exit_two(Widget &&m, bool cond) {
  if (cond) {
    sink_a(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    return;
  }
  sink_b(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
}

void test_caller_multi_exit_two(bool b) {
  // CHECK-LABEL: cir.func {{.*}}test_caller_multi_exit_two
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(%1)
  Widget a;
  multi_exit_two(static_cast<Widget &&>(a), b);
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor (IPA)}}

// Three-way switch, every case moves to its own sink.
void switch_three(Widget &&m, int code) {
  switch (code) {
  case 1:
    sink_a(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    return;
  case 2:
    sink_b(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    return;
  default:
    sink_c(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    return;
  }
}

void test_caller_switch_three(int x) {
  // CHECK-LABEL: cir.func {{.*}}test_caller_switch_three
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(%1)
  Widget a;
  switch_three(static_cast<Widget &&>(a), x);
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor (IPA)}}

// Nested if/else where both inner branches move.
void nested_if_both_move(Widget &&m, bool a, bool b) {
  if (a) {
    if (b) sink_a(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    else   sink_b(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
  } else {
    sink_c(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
  }
}

void test_caller_nested_if_both_move(bool a, bool b) {
  // CHECK-LABEL: cir.func {{.*}}test_caller_nested_if_both_move
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(%1)
  Widget w;
  nested_if_both_move(static_cast<Widget &&>(w), a, b);
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor (IPA)}}

// =====================================================================
// V2 negative cases.
// =====================================================================

// One exit moves, another exits without moving. IPA must reject — the
// no-move path leaves the caller's source live and double-free would
// follow if we eliminated the dtor.
void multi_exit_one_no_move(Widget &&m, bool cond) {
  if (cond) {
    sink_a(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    return;
  }
  // Else path returns without moving.
}

void test_caller_multi_exit_one_no_move(bool b) {
  // CHECK-LABEL: cir.func {{.*}}test_caller_multi_exit_one_no_move
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  multi_exit_one_no_move(static_cast<Widget &&>(a), b);
}

// Use after move on one branch — the moved-from object is observed via
// `use(m)` after the move, so IPA must reject.
void use_after_move_one_path(Widget &&m, bool cond) {
  if (cond) {
    sink_a(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    use(m);
    return;
  }
  sink_b(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
}

void test_caller_use_after_move_one_path(bool b) {
  // CHECK-LABEL: cir.func {{.*}}test_caller_use_after_move_one_path
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  use_after_move_one_path(static_cast<Widget &&>(a), b);
}

// =====================================================================
// V2 positive: callee moves the parameter on every branch of an if/else.
// V1 saw two distinct move sites and bailed; V2's structural guard
// recognizes that both branches move and the cir.return is therefore
// covered by the move set on every dynamic execution.
// =====================================================================

void rref_if_else_moves(Widget &&m, bool cond) {
  if (cond)
    sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
  else
    sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
}

void test_caller_v2_if_else() {
  // CHECK-LABEL: cir.func {{.*}}test_caller_v2_if_else
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(%0)
  Widget a;
  rref_if_else_moves(static_cast<Widget &&>(a), true);
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor (IPA)}}

// =====================================================================
// V2 positive: switch with a default case where every case region moves
// the parameter. The default case is required so that an unmatched value
// does not skip every move.
// =====================================================================

void rref_switch_all_move(Widget &&m, int kind) {
  switch (kind) {
  case 0:
    sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    break;
  case 1:
    sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    break;
  default:
    sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    break;
  }
}

void test_caller_v2_switch() {
  // CHECK-LABEL: cir.func {{.*}}test_caller_v2_switch
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(%0)
  Widget a;
  rref_switch_all_move(static_cast<Widget &&>(a), 0);
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor (IPA)}}

// =====================================================================
// V2 positive: ternary returning a freshly-move-constructed Widget.
// CIR codegens this as a cir.scope containing a cir.if whose then and
// else regions each emit a move-ctor of the parameter into the return
// slot.
// =====================================================================

Widget rref_ternary_ret(Widget &&m, bool cond) {
  return cond ? Widget(static_cast<Widget &&>(m))   // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
              : Widget(static_cast<Widget &&>(m));  // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
}

// The escape gate (-cir-dmdt-reject-escaped, on by default) keeps this
// destructor: the points-to analysis cannot show that the call leaves no
// copy of `a`'s address behind.
void test_caller_v2_ternary_ret() {
  // CHECK-LABEL: cir.func {{.*}}test_caller_v2_ternary_ret
  // CHECK: cir.call @_ZN6WidgetD1Ev(%0)
  Widget a;
  Widget r = rref_ternary_ret(static_cast<Widget &&>(a), true); // expected-remark {{dead-moved-from-dtor: rejected (IPA): the source's address may have escaped before the guaranteed-moving call}}
}

// =====================================================================
// V2 negative: if without an else — the false-branch path doesn't move
// the parameter, so the move set does not guard the function exit.
// =====================================================================

void rref_if_no_else(Widget &&m, bool cond) {
  if (cond)
    sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
}

void test_caller_v2_if_no_else() {
  // CHECK-LABEL: cir.func {{.*}}test_caller_v2_if_no_else
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  rref_if_no_else(static_cast<Widget &&>(a), true);
}

// =====================================================================
// V2 negative: nested if where the inner branch is missing an else.
// The outer else region moves, but on the (a && !b) path the inner if
// is skipped without moving — so V2 must reject.
// =====================================================================

void rref_nested_if(Widget &&m, bool a, bool b) {
  if (a) {
    if (b)
      sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    // inner else missing — (a && !b) reaches the function exit without
    // having executed any move.
  } else {
    sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
  }
}

void test_caller_v2_nested() {
  // CHECK-LABEL: cir.func {{.*}}test_caller_v2_nested
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget w;
  rref_nested_if(static_cast<Widget &&>(w), true, true);
}

// =====================================================================
// V2 negative: switch missing a default case — an unmatched value
// reaches the function exit without executing any move.
// =====================================================================

void rref_switch_no_default(Widget &&m, int kind) {
  switch (kind) {
  case 0:
    sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    break;
  case 1:
    sink(static_cast<Widget &&>(m)); // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference/pointer}}
    break;
  }
}

void test_caller_v2_switch_no_default() {
  // CHECK-LABEL: cir.func {{.*}}test_caller_v2_switch_no_default
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  rref_switch_no_default(static_cast<Widget &&>(a), 0);
}
