// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fclangir -emit-llvm \
// RUN:   -fclangir-debug-info-at-cirgen \
// RUN:   -disable-llvm-passes -debug-info-kind=limited %s -o - | FileCheck %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -emit-llvm \
// RUN:   -disable-llvm-passes -debug-info-kind=limited %s -o - | FileCheck %s

// A coroutine's copy of a parameter takes the parameter's variable, as in
// classic CodeGen's EmitCoroutineBody, when CIRGen describes the debug
// information: the debugger shows the parameter, not a second, artificial
// variable of the same name.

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

void sink(int);
Task co(int n) {
  co_await std::suspend_always{};
  sink(n);
}

// CHECK-LABEL: define {{.*}} @_Z2coi(
// CHECK: #dbg_declare(ptr %{{.*}}, ![[N:[0-9]+]], !DIExpression(),
// CHECK: #dbg_declare(ptr %{{.*}}, ![[N]], !DIExpression(),
// CHECK: ![[N]] = !DILocalVariable(name: "n", arg: 1,
// CHECK-NOT: !DILocalVariable(name: "n",
