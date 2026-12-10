// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android30 -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android30 -fclangir -O1 -emit-llvm %s -o %t.ll
// RUN: FileCheck %s --check-prefix=LLVM --input-file=%t.ll

// The ramp destroys a callee-destructed parameter after coro.end. A parameter
// passed in registers lives in a stack slot of the ramp, and that slot must
// stay out of the coroutine frame, as in classic CodeGen: when an awaiter
// resumes the coroutine inline, the coroutine runs to completion and frees
// its frame before the ramp reaches the destructor.

namespace std {
template <typename T, typename... Args> struct coroutine_traits {
  using promise_type = typename T::promise_type;
};
template <typename Promise = void> struct coroutine_handle;
template <> struct coroutine_handle<void> {
  static coroutine_handle from_address(void *addr) noexcept { return {}; }
  void *address() const noexcept { return nullptr; }
  void resume() const;
};
template <typename Promise> struct coroutine_handle : coroutine_handle<void> {
  static coroutine_handle from_address(void *addr) noexcept { return {}; }
};
struct suspend_never {
  bool await_ready() const noexcept { return true; }
  void await_suspend(coroutine_handle<>) const noexcept {}
  void await_resume() const noexcept {}
};
} // namespace std

struct Eager {
  struct promise_type {
    Eager get_return_object();
    std::suspend_never initial_suspend() noexcept;
    std::suspend_never final_suspend() noexcept;
    void return_void();
    void unhandled_exception();
  };
};

// Resumes the coroutine before returning, as an inline executor does.
struct ResumeInline {
  bool await_ready() const noexcept { return false; }
  void await_suspend(std::coroutine_handle<> h) noexcept;
  void await_resume() const noexcept {}
};

// 8 bytes: passed in a register and stored to a stack slot in the ramp.
struct [[clang::trivial_abi]] Small {
  long *p;
  Small(Small &&o) : p(o.p) { o.p = nullptr; }
  ~Small();
};

Eager run(Small s) {
  co_await ResumeInline{};
  co_return;
}

// CIR-LABEL: cir.func coroutine {{.*}} @_Z3run5Small(
// CIR: %[[S:.*]] = cir.alloca !rec_Small, !cir.ptr<!rec_Small>, ["s", init] {{{.*}}cir.coro_outside_frame}
// CIR: %[[COPY:.*]] = cir.alloca !rec_Small, !cir.ptr<!rec_Small>, ["s", init]
// CIR-NOT: cir.coro_outside_frame
// CIR: cir.call @__builtin_coro_end(
// CIR-NEXT: cir.call @_ZN5SmallD1Ev(%[[S]])

// After CoroSplit the ramp destroys the parameter in its own stack slot,
// never in the frame, which the inline resume may already have freed.
// LLVM-LABEL: define dso_local void @_Z3run5Small(
// LLVM: %[[S:.*]] = alloca %struct.Small
// LLVM: @_Znwm(
// LLVM: call void @_ZN12ResumeInline13await_suspendESt16coroutine_handleIvE(
// LLVM-NEXT: call void @_ZN5SmallD1Ev(ptr {{.*}} %[[S]])
// LLVM: ret void
