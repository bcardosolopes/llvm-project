// A function-local static whose initializer builds a braced list of
// aggregates. The list's element constructors share one cir.cleanup.scope,
// and an exception from any of them has to release the guard
// (__cxa_guard_abort) as it unwinds out of the initializer, or the next call
// finds the initialization still in progress and aborts.
//
// The guard-abort cleanup reaches that scope when it pops, as an append to
// its cleanup region. The dominance check of the append looked at the whole
// region, including the scope's own dispatch, whose uses of values of the
// scope's body are repaired only when the function is complete. So the
// append was dropped at -O1 and above, where that dispatch destroys the
// fields of a partly built element.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -emit-cir %s -o %t.O2.cir
// RUN: FileCheck --input-file=%t.O2.cir %s

namespace std {
template <class E> class initializer_list {
  const E *b;
  unsigned long n;
  constexpr initializer_list(const E *b, unsigned long n) : b(b), n(n) {}

public:
  constexpr initializer_list() noexcept : b(nullptr), n(0) {}
};
} // namespace std

struct S {
  S(int);
  ~S();
};
struct L {
  L(std::initializer_list<int>);
  ~L();
};
struct V {
  S key;
  L h;
};
struct Vec {
  Vec(std::initializer_list<V>);
};

int local(int base) {
  static Vec v = {V{base + 1, {1}}, V{base + 2, {2}}};
  return 0;
}

// The cleanup region of the list's scope releases the guard before the call
// to the Vec constructor, which has a landing pad of its own.
// CHECK-LABEL: cir.func {{.*}}@_Z5locali(
// CHECK:         cir.call @__cxa_guard_acquire
// CHECK:         cir.cleanup.scope {
// CHECK:           cir.call exception @_ZN1LC1ESt16initializer_listIiE(
// CHECK:         } cleanup {
// CHECK-NOT:       cir.call exception
// CHECK:           cir.call @__cxa_guard_abort(
// CHECK:         cir.call exception @_ZN3VecC1ESt16initializer_listI1VE(
// CHECK:         cir.call @__cxa_guard_release(
