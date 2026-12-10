// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fclangir -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes %s -o %t.og.ll
// RUN: FileCheck --input-file=%t.og.ll %s

// A catch handler in a coroutine that ends in a block a label enters after
// `co_return`. The handler end in `CIRGenItaniumCXXABI.cpp` skips its yield
// for a predecessor-less block after `co_return`; the label's block has no
// predecessor at CIRGen time, and the path through the label still calls
// `g(x)` and then `g(100)`.



namespace std {
template <typename T, typename... Args> struct coroutine_traits;
template <typename Promise = void> struct coroutine_handle;
template <> struct coroutine_handle<void> {
  static coroutine_handle from_address(void *addr) noexcept { return {}; }
  void *address() const noexcept { return nullptr; }
};
template <typename Promise> struct coroutine_handle : coroutine_handle<void> {
  static coroutine_handle from_address(void *addr) noexcept { return {}; }
};
struct suspend_always {
  bool await_ready() const noexcept { return false; }
  void await_suspend(coroutine_handle<>) const noexcept {}
  void await_resume() const noexcept {}
};
} // namespace std

struct Task {
  struct promise_type {
    Task get_return_object();
    std::suspend_always initial_suspend() noexcept;
    std::suspend_always final_suspend() noexcept;
    void return_void();
    void unhandled_exception();
  };
};

namespace std {
template <typename... Args> struct coroutine_traits<Task, Args...> {
  using promise_type = Task::promise_type;
};
} // namespace std

void mayThrow();
void g(int);

Task handler_label(int x) {
  co_await std::suspend_always{};
  try {
    mayThrow();
  } catch (...) {
    if (x)
      goto L;
    co_return;
  L:
    g(x);
  }
  g(100);
}
// CHECK-LABEL: define {{.*}} @_Z13handler_labeli(
// CHECK:         {{call|invoke}} void @_Z1gi(i32 noundef %{{.*}})
// CHECK:         {{call|invoke}} void @_Z1gi(i32 noundef 100)
