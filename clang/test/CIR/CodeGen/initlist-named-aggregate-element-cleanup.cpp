// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o %t.cir \
// RUN:   -fcxx-exceptions -fexceptions -std=c++17
// RUN: FileCheck --check-prefix=CIR --input-file=%t.cir %s

// An initializer_list whose elements are aggregates written `V{...}`. Each
// element is built by aggregate initialization, which pushes a cleanup for a
// member once the member is built and deactivates them all when the element
// is complete. The calls in the list's cir.cleanup.scope have no landing pad
// of their own: the scope's one dispatch is emitted after the whole body.
// When the second element's `T` constructor throws, its `key` was already
// built, so the dispatch must still hold the cleanup of `key`, guarded by
// the flag that its deactivation cleared. Popping the cleanup at its
// deactivation left `key` of the partly built element undestroyed.

namespace std {
template <class E> class initializer_list {
  const E *b_;
  decltype(sizeof(0)) s_;

public:
  initializer_list() : b_(nullptr), s_(0) {}
};
} // namespace std

struct S { S(int); ~S(); };
struct T { T(int); ~T(); };
struct V { S key; T t; };
struct Vec { Vec(std::initializer_list<V>); };

void f(int n) { Vec v = {V{n, 1}, V{n, 2}}; }

// CIR-LABEL: cir.func {{.*}}@_Z1fi
//       CIR:   cir.cleanup.scope {
//       CIR:     cir.call exception @_ZN1SC1Ei
//  CIR-NEXT:     %[[ON1:.+]] = cir.const #true
//  CIR-NEXT:     cir.store align(1) %[[ON1]], %[[KEY1:[0-9]+]] : !cir.bool
//       CIR:     cir.call exception @_ZN1TC1Ei
//       CIR:     cir.store align(1) %{{[0-9]+}}, %[[KEY1]] : !cir.bool
//       CIR:     cir.call exception @_ZN1SC1Ei
//  CIR-NEXT:     %[[ON2:.+]] = cir.const #true
//  CIR-NEXT:     cir.store align(1) %[[ON2]], %[[KEY2:[0-9]+]] : !cir.bool
//       CIR:     cir.call exception @_ZN1TC1Ei
//       CIR:     cir.store align(1) %{{[0-9]+}}, %[[KEY2]] : !cir.bool
//       CIR:     cir.yield

// The dispatch destroys `key` of whichever element its flag names, the
// second element's first, then the complete elements.
//       CIR:   } cleanup {
//       CIR:     %[[LIVE2:.+]] = cir.load align(1) %[[KEY2]] : !cir.ptr<!cir.bool>, !cir.bool
//  CIR-NEXT:     cir.if %[[LIVE2]] {
//  CIR-NEXT:       %[[P2:.+]] = cir.load
//  CIR-NEXT:       cir.call @_ZN1SD1Ev(%[[P2]])
//       CIR:     %[[LIVE1:.+]] = cir.load align(1) %[[KEY1]] : !cir.ptr<!cir.bool>, !cir.bool
//  CIR-NEXT:     cir.if %[[LIVE1]] {
//  CIR-NEXT:       %[[P1:.+]] = cir.load
//  CIR-NEXT:       cir.call @_ZN1SD1Ev(%[[P1]])
//       CIR:     cir.do {
//       CIR:       cir.call @_ZN1VD1Ev
//       CIR:   cir.call exception @_ZN3VecC1ESt16initializer_listI1VE
