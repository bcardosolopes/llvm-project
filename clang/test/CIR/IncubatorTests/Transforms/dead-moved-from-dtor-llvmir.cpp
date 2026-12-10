// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-dead-moved-from-dtor -emit-llvm %s -o %t.with.ll
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm %s -o %t.without.ll
// RUN: FileCheck --check-prefix=OPT %s --input-file=%t.with.ll
// RUN: FileCheck --check-prefix=NOOPT %s --input-file=%t.without.ll

// Tests for dead moved-from destructor elimination at the LLVM IR level.
// Verifies that the source object's destructor is eliminated after a move,
// while the destination's destructor is preserved.

namespace std {
template<typename T> struct remove_reference       { typedef T type; };
template<typename T> struct remove_reference<T &>  { typedef T type; };
template<typename T> struct remove_reference<T &&> { typedef T type; };
template<typename T>
typename remove_reference<T>::type &&move(T &&t) noexcept;
}

struct Widget {
  Widget() {}
  // The pass now PROVES that destroying the moved-from
  // source is a no-op instead of assuming it, so the fixture has to model a
  // real owning type -- the move ctor clears the source and the destructor's
  // one side effect is guarded by that null test. The declaration-only move
  // ctor this file used before is now rejected as DmdtMoveCtorNotVisible.
  Widget(Widget &&o) : data(o.data) { o.data = nullptr; }
  ~Widget() { if (data) delete data; }
  int *data;
};

void consume(Widget w);
void use(Widget &w);

// Basic move + consume: source dtor eliminated, consume-temp dtor kept.
// Without opt: 2 dtor calls (source + temp). Optimized: 1 dtor call (temp).
void test_basic_move() {
  // NOOPT-LABEL: define {{.*}}test_basic_move
  // NOOPT: call void @_ZN6WidgetD1Ev
  // NOOPT: call void @_ZN6WidgetD1Ev
  //
  // OPT-LABEL: define {{.*}}test_basic_move
  // OPT: call void @_ZN6WidgetC1EOS_
  // OPT: call void @_Z7consume6Widget
  // Exactly one dtor call remaining (for the temp).
  // OPT: call void @_ZN6WidgetD1Ev
  // OPT-NEXT: ret void
  Widget a;
  consume(std::move(a));
}

// Move to local variable: source dtor eliminated, destination kept.
void test_local_move() {
  // NOOPT-LABEL: define {{.*}}test_local_move
  // NOOPT: call void @_ZN6WidgetD1Ev
  // NOOPT: call void @_ZN6WidgetD1Ev
  //
  // OPT-LABEL: define {{.*}}test_local_move
  // OPT: call void @_ZN6WidgetC1EOS_
  // The destination 'b' should still have its destructor.
  // OPT: call void @_ZN6WidgetD1Ev
  // OPT-NEXT: ret void
  Widget a;
  Widget b(std::move(a));
  use(b);
}

// Conditional move: source dtor must NOT be eliminated.
void test_conditional_move(bool cond) {
  // OPT-LABEL: define {{.*}}test_conditional_move
  // OPT: call void @_ZN6WidgetD1Ev
  // NOOPT-LABEL: define {{.*}}test_conditional_move
  // NOOPT: call void @_ZN6WidgetD1Ev
  Widget a;
  if (cond)
    consume(std::move(a));
}

// Use after move: source dtor must NOT be eliminated.
void test_use_after_move() {
  // OPT-LABEL: define {{.*}}test_use_after_move
  // OPT: call void @_ZN6WidgetD1Ev
  // NOOPT-LABEL: define {{.*}}test_use_after_move
  // NOOPT: call void @_ZN6WidgetD1Ev
  Widget a;
  consume(std::move(a));
  use(a);
}

// Cross-function: a call before the move takes the source by reference.
// The source may have escaped, so its destructor stays: 2 dtor calls either way.
int read_widget(const Widget &w);
void test_use_before_move() {
  // NOOPT-LABEL: define {{.*}}test_use_before_move
  // NOOPT: call void @_ZN6WidgetD1Ev
  // NOOPT: call void @_ZN6WidgetD1Ev
  //
  // OPT-LABEL: define {{.*}}test_use_before_move
  // OPT: call void @_ZN6WidgetC1EOS_
  // OPT: call void @_Z7consume6Widget
  // The call before the move may keep `a`'s address, so both destructors
  // stay (-cir-dmdt-reject-escaped).
  // OPT: call void @_ZN6WidgetD1Ev
  // OPT: call void @_ZN6WidgetD1Ev
  // OPT-NEXT: ret void
  Widget a;
  int x = read_widget(a);
  consume(std::move(a));
}

// Cross-function: multiple calls before the move; the source dtor stays.
void modify(Widget &w);
void test_multi_use_before_move() {
  // NOOPT-LABEL: define {{.*}}test_multi_use_before_move
  // NOOPT: call void @_ZN6WidgetD1Ev
  // NOOPT: call void @_ZN6WidgetD1Ev
  //
  // OPT-LABEL: define {{.*}}test_multi_use_before_move
  // OPT: call void @_ZN6WidgetC1EOS_
  // OPT: call void @_Z7consume6Widget
  // The call before the move may keep `a`'s address, so both destructors
  // stay (-cir-dmdt-reject-escaped).
  // OPT: call void @_ZN6WidgetD1Ev
  // OPT: call void @_ZN6WidgetD1Ev
  // OPT-NEXT: ret void
  Widget a;
  modify(a);
  int x = read_widget(a);
  consume(std::move(a));
}
