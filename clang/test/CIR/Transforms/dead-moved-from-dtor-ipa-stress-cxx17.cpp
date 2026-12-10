// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -fcxx-exceptions -fexceptions -std=c++17 \
// RUN:   -emit-cir %s -o - | FileCheck %s

// V2 IPA stress — no-crash gate: CATEGORY 5: C++17 features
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
// CATEGORY 5: C++17 features
// =====================================================================

// Coroutines and concepts/requires require C++20 and headers; we
// limit to C++17 here. Designated initializers similarly.

struct Pair {
  Widget first;
  Widget second;
};

Pair make_pair_widget();

void test_cat5_structured_binding() {
  auto [x, y] = make_pair_widget();
  sink(static_cast<Widget &&>(x));
  // y is NOT moved — its dtor must remain.
}

// STRESS: if-with-init (C++17) — initializer alloca is in scope of
// the if body.
void cat5_if_with_init() {
  Widget a;
  if (Widget b; g_cond) {
    sink(static_cast<Widget &&>(b));
  }
  use(a);
}

// STRESS: lambda captured-by-move that is never invoked. The capture
// is itself a move-ctor; the lambda's dtor will run the captured
// Widget's dtor on a moved-from state.
void cat5_lambda_capture_by_move() {
  Widget a;
  auto f = [w = static_cast<Widget &&>(a)]() {
    use(const_cast<Widget &>(w));
  };
  (void)f;
}

// Destructor calls left in each function, in output order.
// CHECK-LABEL: cir.func{{.*}} @_ZN4PairD2Ev(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZN4PairD1Ev(
// CHECK: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z28test_cat5_structured_bindingv(
// CHECK-COUNT-4: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z17cat5_if_with_initv(
// CHECK-COUNT-6: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZZ27cat5_lambda_capture_by_movevEN3$_0D2Ev(
// CHECK: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_ZZ27cat5_lambda_capture_by_movevEN3$_0D1Ev(
// CHECK: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z27cat5_lambda_capture_by_movev(
// CHECK-COUNT-3: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
