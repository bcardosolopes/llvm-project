// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fno-builtin \
// RUN:   -fclangir -fclangir-dead-moved-from-dtor -emit-cir \
// RUN:   -mllvm -cir-dmdt-reject-escaped=false \
// RUN:   -clangir-verify-diagnostics %s -o /dev/null
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fno-builtin \
// RUN:   -fclangir -fclangir-dead-moved-from-dtor -emit-cir \
// RUN:   -mllvm -cir-dmdt-reject-escaped=false \
// RUN:   -mmlir --mlir-print-ir-after=cir-dead-moved-from-dtor %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s
//
// The escape gate is off here: under -fno-builtin the declared std::move is
// an unknown call that may keep the address, so the gate keeps every
// destructor below. These lines test the walk itself.
//
// dead-moved-from-dtor identity/forwarding-call walk.
//
// When the move source is produced by an identity/forwarding call
// (std::move / std::forward / std::addressof / ...), the alloca-root walk now
// continues *through* that call to its forwarded argument, re-rooting the whole
// analysis onto the underlying object so its dead moved-from destructor can be
// eliminated.
//
// These std:: helpers are normally BUILTIN-FOLDED at CIRGen to a bare pointer
// (no call at all), so they only survive as real cir.call ops under
// -fno-builtin (used here to exercise the walk deterministically) or when the
// builtin table otherwise misses them. A NON-identity call (e.g. an accessor
// like vector::back() that returns a reference into another object with its own
// lifetime/dtor) must NOT be walked through -- doing so would be unsound -- and
// stays rejected as ViaCallResult.

namespace std {
template <typename T> struct remove_reference { typedef T type; };
template <typename T> struct remove_reference<T &> { typedef T type; };
template <typename T> struct remove_reference<T &&> { typedef T type; };
template <typename T>
typename remove_reference<T>::type &&move(T &&t) noexcept;
template <typename T>
T &&forward(typename remove_reference<T>::type &t) noexcept;
} // namespace std

struct Widget {
  Widget() {}
  // The pass now PROVES that destroying the moved-from
  // source is a no-op instead of assuming it, so the fixture has to model a
  // real owning type -- the move ctor clears the source and the destructor's
  // one side effect is guarded by that null test. The declaration-only move
  // ctor this file used before is now rejected as DmdtMoveCtorNotVisible.
  Widget(Widget &&o) : data(o.data) { o.data = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~Widget() { if (data) delete data; }
  int *data;
};
void consume(Widget w);

// =====================================================================
// Positive: identity/forwarding call surviving as a real cir.call, whose
// argument is a local alloca -- the source object's dtor is eliminated.
// =====================================================================

// 1. std::move survives as a cir.call (-fno-builtin); walk through it to the
//    local alloca and eliminate that object's destructor.
void test_identity_move() {
  // CHECK-LABEL: cir.func {{.*}}@_Z18test_identity_movev
  // CHECK: cir.call @_ZSt4move
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(%0)
  Widget a;
  consume(std::move(a)); // expected-remark {{move source chased through identity/forwarding call}}
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

// 2. Chained forwarders: std::move(std::forward<Widget&>(a)). The multi-hop
//    identity chase (bounded) resolves to the same local alloca.
void test_identity_chain() {
  // CHECK-LABEL: cir.func {{.*}}@_Z19test_identity_chainv
  // CHECK-NOT: cir.call @_ZN6WidgetD1Ev(%0)
  Widget a;
  consume(std::move(std::forward<Widget &>(a))); // expected-remark {{move source chased through identity/forwarding call}}
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

// =====================================================================
// Negative: a NON-identity accessor call must NOT be walked through.
// std::move(h.back()) forwards a reference RETURNED BY h.back() -- an object
// living in another region with its own dtor -- so the source stays rejected
// as a call result (ViaCallResult), and no destructor is eliminated.
// =====================================================================
struct Holder {
  Widget &back();
};
void test_accessor_not_identity(Holder &h) {
  // CHECK-LABEL: cir.func {{.*}}test_accessor_not_identity
  // The outer std::move IS an identity call (stripped, 1 hop -> analysis
  // remark), but the walk then fails at the inner NON-identity accessor
  // h.back(), so the source stays rejected as a call result. (In a normal
  // build std::move builtin-folds, so there is no forwarder call to strip and
  // the analysis remark does not fire -- this only surfaces under -fno-builtin.)
  // expected-remark@+2 {{move source chased through identity/forwarding call}}
  // expected-remark@+1 {{dead-moved-from-dtor: rejected: move source is a call result}}
  consume(std::move(h.back()));
}
