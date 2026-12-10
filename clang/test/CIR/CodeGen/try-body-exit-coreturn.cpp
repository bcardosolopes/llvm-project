// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

// A co_return that leaves a try body past an object declared outside the try
// runs that object's destructor after the try, as a return does: a destructor
// that throws there must not unwind into the try's own handlers.

namespace std {
template <class R, class... A> struct coroutine_traits {
  using promise_type = typename R::promise_type;
};
template <class P = void> struct coroutine_handle;
template <> struct coroutine_handle<void> {
  void *p = nullptr;
  static coroutine_handle from_address(void *a) noexcept {
    coroutine_handle h;
    h.p = a;
    return h;
  }
  void *address() const noexcept { return p; }
};
template <class P> struct coroutine_handle : coroutine_handle<> {
  static coroutine_handle from_promise(P &pr) noexcept {
    coroutine_handle h;
    h.p = __builtin_coro_promise(&pr, alignof(P), true);
    return h;
  }
  static coroutine_handle from_address(void *a) noexcept {
    coroutine_handle h;
    h.p = a;
    return h;
  }
};
} // namespace std
struct always {
  bool await_ready() noexcept { return false; }
  void await_suspend(std::coroutine_handle<>) noexcept {}
  void await_resume() noexcept {}
};
struct Task {
  struct promise_type {
    Task get_return_object() { return {}; }
    always initial_suspend() noexcept { return {}; }
    always final_suspend() noexcept { return {}; }
    void return_void() {}
    void unhandled_exception() {}
  };
};

struct NX {
  ~NX() noexcept(false);
};
struct N {
  ~N();
};
void handled();

Task co(int k) {
  NX a;
  try {
    N b;
    if (k == 0)
      co_return;
  } catch (int) {
    handled();
  }
}

// CHECK-LABEL: cir.func {{.*}}@_Z2coi(
// CHECK:         cir.call exception @_ZN4Task12promise_type11return_voidEv(
// CHECK:         cir.yield
// CHECK-NEXT:    }
// CHECK-NEXT:    cir.call @_ZN1ND1Ev(
// CHECK-NOT:     @_ZN2NXD1Ev
// CHECK:         cir.goto "[[EXIT:_Z2coi.__named_try_exit.[0-9]+]]"
// CHECK:         } catch [type
// CHECK:         cir.label "[[EXIT]]"
// CHECK-NEXT:    cir.call exception @_ZN2NXD1Ev(
// CHECK:         cir.goto "_Z2coi.__coro_final"
