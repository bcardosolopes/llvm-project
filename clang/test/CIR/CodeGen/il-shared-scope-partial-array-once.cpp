// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

// An initializer_list array built in a shared cir.cleanup.scope: the scope's
// dispatch destroys the elements built so far with no flag to test. The
// partial-array cleanup gets a flag later, when it is deactivated after the
// list, and with an object alive around the list and element temporaries
// whose destructor can throw, a scope forms around the list whose cleanup
// tests that flag. The dispatch clears the flag after its destroy, so a throw
// from a later element destroys the first one once, as in classic CodeGen.

namespace std {
typedef decltype(sizeof(0)) size_t;
template <class E> class initializer_list {
  const E *b;
  size_t n;
  constexpr initializer_list(const E *b, size_t n) : b(b), n(n) {}

public:
  constexpr initializer_list() : b(nullptr), n(0) {}
};
} // namespace std

struct N {
  ~N();
};
struct O {
  O(int);
  ~O() noexcept(false);
};
struct W {
  W(const O &);
  ~W();
};

void f() {
  N n;
  std::initializer_list<W> l = {W(O(1)), W(O(2))};
}

// CHECK-LABEL: cir.func {{.*}}@_Z1fv(
// CHECK:         cir.cleanup.scope {
// CHECK:           cir.cleanup.scope {
// CHECK:           } cleanup {
// CHECK:             cir.call @_ZN1WD1Ev(
// CHECK:             %[[F:.*]] = cir.const #false
// CHECK-NEXT:        cir.store align(1) %[[F]], %[[FLAG:[0-9]+]] :
// CHECK-NEXT:        cir.yield
// CHECK-NEXT:      }
// CHECK:         } cleanup {
// CHECK-NEXT:      %[[L:.*]] = cir.load align(1) %[[FLAG]] :
// CHECK-NEXT:      cir.if %[[L]] {
// CHECK:             cir.call @_ZN1WD1Ev(
