// RUN: %clang_cc1 -std=c++20 -triple aarch64-none-linux-android29 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=CIR

// A coroutine can resume on another thread, so a thread-local static's
// address is built again after a suspend point, not reused from before it.

namespace std {
template <class Promise = void>
struct coroutine_handle {
  static coroutine_handle from_address(void *) noexcept;
};
template <>
struct coroutine_handle<void> {
  template <class PromiseType>
  coroutine_handle(coroutine_handle<PromiseType>) noexcept;
  static coroutine_handle from_address(void *);
};
template <class Ret, typename... T>
struct coroutine_traits { using promise_type = typename Ret::promise_type; };
struct suspend_never {
  bool await_ready() noexcept { return true; }
  void await_suspend(coroutine_handle<>) noexcept {}
  void await_resume() noexcept {}
};
struct suspend_always {
  bool await_ready() noexcept { return false; }
  void await_suspend(coroutine_handle<>) noexcept {}
  void await_resume() noexcept {}
};
} // namespace std

struct task {
  struct promise_type {
    task get_return_object() { return {}; }
    std::suspend_never initial_suspend() { return {}; }
    std::suspend_never final_suspend() noexcept { return {}; }
    void return_void() {}
    void unhandled_exception() {}
  };
};

int use(int *);

task co() {
  static thread_local int t;
  use(&t);
  co_await std::suspend_always{};
  use(&t);
}
// CIR-LABEL: cir.func coroutine {{.*}} @_Z2cov(
// CIR:         cir.get_global thread_local @_ZZ2covE1t
// CIR-NEXT:    %[[A:.*]] = cir.get_global thread_local @_ZZ2covE1t
// CIR-NEXT:    cir.call {{.*}}@_Z3usePi(%[[A]])
// CIR:         cir.await(user,
// CIR:         %[[B:.*]] = cir.get_global thread_local @_ZZ2covE1t
// CIR-NEXT:    cir.call {{.*}}@_Z3usePi(%[[B]])
