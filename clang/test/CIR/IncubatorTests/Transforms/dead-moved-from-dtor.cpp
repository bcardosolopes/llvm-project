// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-dead-moved-from-dtor -emit-cir -clangir-verify-diagnostics %s -o /dev/null
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-dead-moved-from-dtor -emit-cir -mmlir --mlir-print-ir-after=cir-dead-moved-from-dtor %s -o /dev/null 2>&1 | FileCheck %s

// Comprehensive tests for dead moved-from destructor elimination.
//
// This optimization eliminates destructors of objects that have been
// moved-from when the destructor is the only remaining operation on
// the moved-from object. For the types below -- and for the standard
// library types they model -- the moved-from destructor is a no-op, so
// eliminating it avoids function call overhead.
//
// The optimization requires:
// 1. The source of the move is a local alloca.
// 2. All uses of the source pointer are: ctor, move-ctor, dtor,
//    or lifetime markers -- no "other" uses.
// 3. The move constructor unconditionally dominates all candidate
//    destructors (no conditional moves).
// 4. Destroying the moved-from state is provably a no-op: the move
//    ctor's body must be visible here and must clear
//    every member the destructor acts on, and the destructor's every
//    side effect must be guarded by a null test on one of those cleared
//    members. There is still no restriction to standard library types --
//    the proof is structural, on the bodies, not on the name.
//
// Condition 4 is why the fixtures below carry inline move constructors and
// destructors instead of the bare declarations they had before. A
// declaration-only move ctor is now rejected as DmdtMoveCtorNotVisible,
// because the moved-from state is genuinely unknowable from this TU. See
// clang/test/CIR/Transforms/dead-moved-from-dtor-nontrivial-moved-from.cpp
// for the shape condition 4 was added to reject.

namespace std {

template<typename T> struct remove_reference       { typedef T type; };
template<typename T> struct remove_reference<T &>  { typedef T type; };
template<typename T> struct remove_reference<T &&> { typedef T type; };

template<typename T>
typename remove_reference<T>::type &&move(T &&t) noexcept;

} // std namespace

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

void consume(Widget w);
void use(Widget &w);

// =====================================================================
// Positive cases: destructor should be eliminated
// =====================================================================

// 1. Basic move + destroy -- the simplest case.
void test_basic_move() {
  // CHECK-LABEL: cir.func {{.*}}@_Z15test_basic_movev
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(%0)
  Widget a;
  consume(std::move(a));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

// 2a. First of two independent moves.
void test_multi_move_a() {
  // CHECK-LABEL: cir.func {{.*}}@_Z17test_multi_move_av
  Widget a;
  consume(std::move(a));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

// 2b. Second of two independent moves.
void test_multi_move_b() {
  // CHECK-LABEL: cir.func {{.*}}@_Z17test_multi_move_bv
  Widget b;
  consume(std::move(b));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

// 3. Move in a loop body (per-iteration alloca).
void test_loop_move() {
  // CHECK-LABEL: cir.func {{.*}}@_Z14test_loop_movev
  for (int i = 0; i < 10; ++i) {
    Widget w;
    consume(std::move(w));
  } // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}
}

// 4. Move to a local variable -- a's dtor eliminated, b's remains.
void test_local_move() {
  // CHECK-LABEL: cir.func {{.*}}@_Z15test_local_movev
  Widget a;
  Widget b(std::move(a));
  use(b);
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

// =====================================================================
// Negative cases: destructor must NOT be eliminated
// =====================================================================

// 5. Conditional move -- object may not have been moved.
void test_conditional_move(bool cond) {
  // CHECK-LABEL: cir.func {{.*}}@_Z21test_conditional_moveb
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  if (cond)
    consume(std::move(a)); // expected-remark {{dead-moved-from-dtor: rejected: move does not effectively dominate any candidate destructor}}
}

// 6. Use after move -- object is reused after being moved from.
void test_use_after_move() {
  // CHECK-LABEL: cir.func {{.*}}test_use_after_move
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  consume(std::move(a)); // expected-remark {{dead-moved-from-dtor: rejected: source has non-ctor/non-dtor use that does not strictly precede the move}}
  use(a);
}

// 7. Address taken -- pointer to the object might be observed.
void observe(Widget *p);
void test_address_taken() {
  // CHECK-LABEL: cir.func {{.*}}test_address_taken
  Widget a;
  Widget *p = &a;
  observe(p);
  consume(std::move(a)); // expected-remark {{dead-moved-from-dtor: rejected: source has non-call-like use}}
}

// 8. Non-trivial function call on source after move.
void inspect(Widget &w);
void test_call_after_move() {
  // CHECK-LABEL: cir.func {{.*}}test_call_after_move
  Widget a;
  consume(std::move(a)); // expected-remark {{dead-moved-from-dtor: rejected: source has non-ctor/non-dtor use that does not strictly precede the move}}
  inspect(a);
}

// =====================================================================
// Cross-function cases: a call before the move that takes the source by
// reference may keep its address, and code after the move could then store a
// live value into it. The source keeps its destructor
// (-cir-dmdt-reject-escaped, on by default).
// =====================================================================

// 9. Method call before move -- dtor should be eliminated.
int read_widget(const Widget &w);
void test_method_before_move() {
  // CHECK-LABEL: cir.func {{.*}}test_method_before_move
  // CHECK: cir.call @_ZN6WidgetD1Ev(%0)
  Widget a;
  int x = read_widget(a);
  consume(std::move(a)); // expected-remark {{dead-moved-from-dtor: rejected: the source's address may have escaped before the move}}
}

// 10. use_ref before move -- dtor should be eliminated.
void test_ref_before_move() {
  // CHECK-LABEL: cir.func {{.*}}test_ref_before_move
  // CHECK: cir.call @_ZN6WidgetD1Ev(%0)
  Widget a;
  use(a);
  consume(std::move(a)); // expected-remark {{dead-moved-from-dtor: rejected: the source's address may have escaped before the move}}
}

// 11. Multiple uses before move -- dtor should be eliminated.
void modify(Widget &w);
void test_multi_use_before_move() {
  // CHECK-LABEL: cir.func {{.*}}test_multi_use_before_move
  // CHECK: cir.call @_ZN6WidgetD1Ev(%0)
  Widget a;
  modify(a);
  int x = read_widget(a);
  use(a);
  consume(std::move(a)); // expected-remark {{dead-moved-from-dtor: rejected: the source's address may have escaped before the move}}
}

// 12. Move to local with prior uses -- dtor should be eliminated.
void test_use_then_local_move() {
  // CHECK-LABEL: cir.func {{.*}}test_use_then_local_move
  Widget a;
  use(a);
  Widget b(std::move(a)); // expected-remark {{dead-moved-from-dtor: rejected: the source's address may have escaped before the move}}
  use(b);
}

// 13. Use before move + use after move -- dtor must NOT be eliminated.
void test_use_before_and_after_move() {
  // CHECK-LABEL: cir.func {{.*}}test_use_before_and_after_move
  // CHECK: cir.call @_ZN6WidgetD1Ev(
  Widget a;
  use(a);
  consume(std::move(a)); // expected-remark {{dead-moved-from-dtor: rejected: source has non-ctor/non-dtor use that does not strictly precede the move}}
  inspect(a);
}

// =====================================================================
// Multi-block / function-body-level move cases
// (regression coverage: previously the dominance check required the move's
// parent to be a cir::ScopeOp, so any move at function-body level — i.e.
// directly inside the cir.func entry block — bailed out unconditionally.
// These tests exercise the fixed mlir::DominanceInfo-based path.)
// =====================================================================

// 14. Move at function-body level after a sibling cir.scope (a stripped-down
//     version of the diagnostic-report pattern). The for-loop scope runs to
//     completion before the move; the move's source has its only dtor at the
//     normal function exit, after the move.
bool predicate(const Widget &);
Widget test_post_loop_move(int n) {
  // CHECK-LABEL: cir.func {{.*}}test_post_loop_move
  Widget firstMatch;
  for (int i = 0; i < n; ++i) {
    Widget candidate;
    (void)predicate(candidate);
  }
  return std::move(firstMatch);
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

// 15. Move at function-body level with a return statement in between
//     branches (multi-block function via early return). The post-move dtor
//     should be eliminated; the early-exit dtor (which fires *before* the
//     move on the n<0 path) must be left alone.
void early_exit_path(int n);
Widget test_early_return_then_move(int n) {
  // CHECK-LABEL: cir.func {{.*}}test_early_return_then_move
  Widget result;
  if (n < 0) {
    early_exit_path(n);
    return Widget{};
  }
  return std::move(result); // expected-remark {{dead-moved-from-dtor: partial: some candidate destructors are on early-exit paths and were skipped; eliminating only the dominated ones}}
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

// =====================================================================
// Non-call-like pre-move uses (regression coverage for the relaxed
// "non-call-like use" check). The optimization should fire when a load,
// store, get_member, or cast on the source happens *before* the move and
// any derived pointers don't escape past the move.
// =====================================================================

struct Box {
  Box() {}
  // The pass now PROVES that destroying the moved-from
  // source is a no-op instead of assuming it, so the fixture has to model a
  // real owning type -- the move ctor clears the source and the destructor's
  // one side effect is guarded by that null test. The declaration-only move
  // ctor this file used before is now rejected as DmdtMoveCtorNotVisible.
  Box(Box &&o) : payload(o.payload), owned(o.owned) { o.owned = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~Box() { if (owned) delete owned; }
  int payload;
  int *owned;
};
void consume_box(Box b);

// 16. Direct field read of a member (cir.get_member + cir.load) before move.
//     The dtor of the source should still be eliminable: the field read
//     happens before the move, captures only a snapshot of the data, and
//     the derived pointer (the get_member result) is fully consumed before
//     the move.
int test_field_read_then_move() {
  // CHECK-LABEL: cir.func {{.*}}test_field_read_then_move
  Box b;
  int x = b.payload;
  consume_box(std::move(b));
  return x;
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

// 17. Field write before move -- store-as-address. The store's address
//     operand is the get_member result (a derived pointer of the source);
//     the value being stored is unrelated. Dtor should be eliminated.
void test_field_write_then_move() {
  // CHECK-LABEL: cir.func {{.*}}test_field_write_then_move
  Box b;
  b.payload = 42;
  consume_box(std::move(b));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

// 18. Negative case: the source's *address* itself escapes via a store.
//     This must still be rejected -- the captured address could be used
//     post-move to observe the moved-from state.
void take_box_ptr(Box *p);
void test_address_escape_then_move() {
  // CHECK-LABEL: cir.func {{.*}}test_address_escape_then_move
  Box b;
  Box *p = &b;
  take_box_ptr(p);
  consume_box(std::move(b)); // expected-remark {{dead-moved-from-dtor: rejected: source has non-call-like use}}
}
