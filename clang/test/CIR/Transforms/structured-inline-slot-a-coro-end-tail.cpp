// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android30 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a remarks=true' \
// RUN:   -o %t.out.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: cir-translate --cir-to-llvmir %t.out.cir -o - | FileCheck %s
//
// The ramp of a coroutine destroys a callee-destructed parameter after its
// `__builtin_coro_end`. FlattenCFG gives every suspend the block that holds
// that `coro.end` as its return, and finds it only when the block reaches
// `cir.return` without control flow. Inlined there, the destructor's `if`
// would make it add a second `coro.end` that falls through, which CoroSplit
// rejects. So a call after `coro.end` stays a call, even an always_inline
// one; the same destructor before `coro.end` is inlined.

namespace std {
template <typename T, typename... Args> struct coroutine_traits {
  using promise_type = typename T::promise_type;
};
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

void release(long *);

// Passed in a register, so the callee destroys it.
struct [[clang::trivial_abi]] Small {
  long *p;
  Small(Small &&o) : p(o.p) { o.p = nullptr; }
  __attribute__((always_inline)) ~Small() {
    if (p)
      release(p);
  }
};

// REMARK-DAG: inlined _ZN5SmallD1Ev (always_inline)
// REMARK-DAG: kept _ZN5SmallD1Ev: after coro.end
// CHECK-LABEL: define {{.*}} @_Z3run5Small(
// CHECK-COUNT-1: call void @llvm.coro.end(ptr null, i1 false
// CHECK-NOT: call void @llvm.coro.end(ptr null, i1 false
// CHECK: ret
Task run(Small s) {
  co_await std::suspend_always{};
  co_return;
}
