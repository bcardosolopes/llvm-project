// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -fcxx-exceptions -fexceptions -std=c++17 \
// RUN:   -emit-cir %s -o - | FileCheck %s

// V2 IPA stress — no-crash gate: CATEGORY 3: Templated code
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
// CATEGORY 3: Templated code
// =====================================================================

template <bool DoMove>
void cat3_template_conditional(Widget &&m) {
  if constexpr (DoMove) {
    sink(static_cast<Widget &&>(m));
  } else {
    use(m);
  }
}

void test_cat3_template_yes() {
  // EXPECT: dtor eliminated. OBSERVED: eliminated.
  Widget a;
  cat3_template_conditional<true>(static_cast<Widget &&>(a));
}

void test_cat3_template_no() {
  // EXPECT: dtor preserved. OBSERVED: preserved.
  Widget a;
  cat3_template_conditional<false>(static_cast<Widget &&>(a));
}

template <typename T> struct Tag { using type = T; };

template <typename T>
auto cat3_tag_dispatch(Widget &&m, Tag<T>) -> decltype((void)T()) {
  sink(static_cast<Widget &&>(m));
}

void test_cat3_tag_dispatch() {
  // EXPECT: eliminated. OBSERVED: eliminated.
  Widget a;
  cat3_tag_dispatch(static_cast<Widget &&>(a), Tag<int>{});
}

template <typename T>
void cat3_overloaded(Widget &&m, T) {
  sink(static_cast<Widget &&>(m));
}

void cat3_overloaded(Widget &&m, double) {
  use(m); // doesn't move
}

void test_cat3_overloaded_move() {
  // EXPECT: eliminated. OBSERVED: eliminated.
  Widget a;
  cat3_overloaded(static_cast<Widget &&>(a), 1);
}

void test_cat3_overloaded_nomove() {
  // EXPECT: preserved. OBSERVED: preserved.
  Widget a;
  cat3_overloaded(static_cast<Widget &&>(a), 1.0);
}

// Destructor calls left in each function, in output order.
// CHECK-LABEL: cir.func{{.*}} @_Z22test_cat3_template_yesv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z25cat3_template_conditionalILb1EEvO6Widget(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z21test_cat3_template_nov(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z25cat3_template_conditionalILb0EEvO6Widget(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z22test_cat3_tag_dispatchv(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z17cat3_tag_dispatchIiEDTcvvcvT__EEO6Widget3TagIS0_E(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z15cat3_overloadedO6Widgetd(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z25test_cat3_overloaded_movev(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z15cat3_overloadedIiEvO6WidgetT_(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-LABEL: cir.func{{.*}} @_Z27test_cat3_overloaded_nomovev(
// CHECK-COUNT-2: cir.call @{{.*}}D{{[12]}}Ev(
// CHECK-NOT: cir.call @{{.*}}D{{[12]}}Ev(
