// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fclangir -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes %s -o %t.ll
// RUN: FileCheck %s --input-file=%t.ll
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fclangir -fcxx-exceptions -fexceptions -emit-llvm -O1 %s -o %t-split.ll
// RUN: FileCheck %s --input-file=%t-split.ll --check-prefix=SPLIT
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fclangir -fclangir-mem2reg -fcxx-exceptions -fexceptions -emit-llvm -O2 -disable-llvm-passes %s -o %t-mem2reg.ll
// RUN: FileCheck %s --input-file=%t-mem2reg.ll
// RUN: FileCheck %s --input-file=%t-mem2reg.ll --check-prefix=MEM2REG
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fclangir -fclangir-mem2reg -fcxx-exceptions -fexceptions -emit-obj -O2 %s -o %t.o

// A handler in a coroutine body is nested in the implicit try whose handler
// calls unhandled_exception(). An exception thrown by the handler's
// __cxa_end_catch belongs to that handler, as in classic CodeGen. It must not
// land in a pad that runs the ramp's cleanups, such as the destruction of a
// callee-destructed parameter: the resume clone would then read the caller's
// dead argument storage.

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

struct [[clang::trivial_abi]] Callback {
  Callback(Callback &&) noexcept;
  ~Callback();
  void *a, *b, *c;
};

void mayThrow();
void use(Callback &);

Task catchAll(Callback cb) {
  co_await std::suspend_always{};
  try {
    mayThrow();
  } catch (...) {
    use(cb);
  }
}

// No landing pad of the coroutine runs the handler's __cxa_end_catch into the
// ramp's cleanups; after coro.begin, the parameter is destroyed only after
// coro.end, or behind coro.is_in_ramp on an unwind path.
// CHECK-LABEL: define dso_local void @_Z8catchAll8Callback(
// CHECK-NOT:     lpad.endcatch.cleanup
// CHECK:         {{call|invoke}} void @_ZN4Task12promise_type19unhandled_exceptionEv(
// CHECK-NOT:     lpad.endcatch.cleanup
// CHECK:       {{^}$}}

// With mem2reg, which the driver runs at -O1 and above, the parameter
// reaches the cleanups as the argument itself. The __cxa_end_catch after
// unhandled_exception() still unwinds into the coroutine's own landing pad: it
// ends the coroutine and runs the frame's cleanup only in the ramp, as classic
// CodeGen's does. The -O2 object above shows that CoroSplit accepts it.
// MEM2REG-LABEL: define dso_local void @_Z8catchAll8Callback(
// MEM2REG:           to label %{{.*}} unwind label %lpad.endcatch.coro
// MEM2REG:       lpad.endcatch.coro:
// MEM2REG-NEXT:    landingpad
// MEM2REG-NEXT:      cleanup
// MEM2REG-NEXT:    call void @llvm.coro.end(ptr null, i1 true, token none)
// MEM2REG-NEXT:    %InRamp = call i1 @llvm.coro.is_in_ramp()

// The resume clone destroys nothing but the frame's copy of the parameter.
// SPLIT-LABEL: define internal fastcc void @_Z8catchAll8Callback.resume(
// SPLIT-NOT:     call void @_ZN8CallbackD1Ev(ptr {{.*}}%{{([0-9]+|\.reload[0-9]*)}})
// SPLIT:       {{^}$}}
