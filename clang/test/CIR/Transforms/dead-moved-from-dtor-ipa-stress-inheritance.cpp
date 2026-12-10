// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -fcxx-exceptions -fexceptions -std=c++17 \
// RUN:   -emit-cir %s -o - | FileCheck %s

// V2 IPA stress — no-crash gate: CATEGORY 4: Inheritance & virtual dispatch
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
// CATEGORY 4: Inheritance & virtual dispatch
// =====================================================================

struct Base {
  Base();
  virtual ~Base();
  virtual void take(Widget &&w) {
    use(w); // base does NOT move
  }
};

struct Derived : Base {
  ~Derived() override;
  void take(Widget &&w) override {
    sink(static_cast<Widget &&>(w));
  }
};

// STRESS: caller passes Widget&& to a virtual method. The IPA cannot
// know the dynamic type — must conservatively reject.
// EXPECT: dtor preserved (callee unknown).
void cat4_virtual_dispatch(Base &b) {
  Widget a;
  b.take(static_cast<Widget &&>(a));
}

void test_cat4_virtual_concrete() {
  Derived d;
  cat4_virtual_dispatch(d);
}

// STRESS: callee that is a member function of a multiply-inherited
// class — `this` adjustment thunks may exist.
struct AnotherBase {
  AnotherBase();
  virtual ~AnotherBase();
  virtual void other() {}
};

struct MultiDerived : AnotherBase, Base {
  void take(Widget &&w) override {
    sink(static_cast<Widget &&>(w));
  }
};

void test_cat4_multi_inherit() {
  MultiDerived md;
  Widget a;
  md.take(static_cast<Widget &&>(a));
}

// Destructor calls left in each function, in output order.
// CHECK-LABEL: cir.func{{.*}} @_Z21cat4_virtual_dispatchR4Base(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZN7DerivedC2Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZN7DerivedC1Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z26test_cat4_virtual_concretev(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZN12MultiDerivedC2Ev(
// CHECK: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZN12MultiDerivedC1Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZN12MultiDerivedD2Ev(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZN12MultiDerivedD1Ev(
// CHECK: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZN12MultiDerived4takeEO6Widget(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z23test_cat4_multi_inheritv(
// CHECK-COUNT-4: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZThn8_N12MultiDerivedD1Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZThn8_N12MultiDerived4takeEO6Widget(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZN12MultiDerivedD0Ev(
// CHECK: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZN11AnotherBase5otherEv(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZThn8_N12MultiDerivedD0Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
