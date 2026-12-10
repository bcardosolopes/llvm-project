// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir --check-prefix=CIR
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fclangir -emit-llvm -disable-llvm-passes %s -o %t.ll
// RUN: FileCheck %s --input-file=%t.ll --check-prefix=LLVM
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fclangir -emit-llvm -O1 %s -o %t-split.ll
// RUN: FileCheck %s --input-file=%t-split.ll --check-prefix=SPLIT
// With exceptions, and with mem2reg as the driver runs it at -O1 and
// above, CoroSplit accepts the -O2 object.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fclangir -fclangir-mem2reg -fcxx-exceptions -fexceptions -emit-obj -O2 %s -o %t.o

// A by-value parameter of a trivial_abi class is destroyed by the callee, but
// it lives in the caller's argument storage. In a coroutine only the ramp may
// destroy it, after coro.end; the coroutine's teardown destroys just the
// frame's copy. Destroying the parameter at teardown reads the caller's dead
// stack once the coroutine has been suspended and resumed.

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
struct nothrow_t {};
constexpr nothrow_t nothrow = {};
struct suspend_always {
  bool await_ready() const noexcept { return false; }
  void await_suspend(coroutine_handle<>) const noexcept {}
  void await_resume() const noexcept {}
};
} // namespace std

void *operator new(decltype(sizeof(int)), const std::nothrow_t &) noexcept;
void operator delete(void *, const std::nothrow_t &) noexcept;

struct Task {
  struct promise_type {
    Task get_return_object();
    std::suspend_always initial_suspend() noexcept;
    std::suspend_always final_suspend() noexcept;
    void return_void();
    void unhandled_exception();
  };
};

struct OnFailure {
  struct promise_type {
    static OnFailure get_return_object_on_allocation_failure();
    OnFailure get_return_object();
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
template <typename... Args> struct coroutine_traits<OnFailure, Args...> {
  using promise_type = OnFailure::promise_type;
};
} // namespace std

// 24 bytes: passed indirectly on AArch64, so the callee gets a pointer into
// the caller's frame.
struct [[clang::trivial_abi]] Callback {
  Callback(Callback &&) noexcept;
  ~Callback();
  void *a, *b, *c;
};

void use(Callback &);

Task byValue(Callback cb) {
  co_await std::suspend_always{};
  use(cb);
}

// CIR-LABEL: cir.func {{.*}}@_Z7byValue8Callback(
// CIR:         cir.label "_Z7byValue8Callback.__coro_destroy"
// CIR:         cir.call @_ZN8CallbackD1Ev(%[[COPY:[0-9]+]])
// CIR-NOT:     cir.call @_ZN8CallbackD1Ev
// CIR:         cir.call @__builtin_coro_free
// CIR-NOT:     cir.call @_ZN8CallbackD1Ev
// CIR:         cir.call @__builtin_coro_end
// CIR-NEXT:    cir.call @_ZN8CallbackD1Ev(%{{[0-9]+}})
// CIR:         cir.return

// LLVM-LABEL: define dso_local void @_Z7byValue8Callback(
// LLVM:         %[[ARG:[0-9]+]] = load ptr, ptr
// LLVM:         %[[COPY:[0-9]+]] = alloca %struct.Callback
// LLVM:         call ptr @llvm.coro.begin(
// LLVM:         call void @_ZN8CallbackC1EOS_(ptr {{.*}}%[[COPY]], ptr {{.*}}%[[ARG]])
// LLVM-NOT:     call void @_ZN8CallbackD1Ev(
// LLVM:         call void @_ZN8CallbackD1Ev(ptr {{.*}}%[[COPY]])
// LLVM-NEXT:    call void @llvm.lifetime.end.p0(ptr %[[COPY]])
// LLVM-NEXT:    call ptr @llvm.coro.free(
// LLVM-NOT:     call void @_ZN8CallbackD1Ev(
// LLVM:         call void @llvm.coro.end(ptr null, i1 false, token none)
// LLVM-NEXT:    call void @_ZN8CallbackD1Ev(ptr {{.*}}%[[ARG]])
// LLVM-NEXT:    ret void

// The destroy clone destroys only the frame's copy.
// SPLIT-LABEL: define internal fastcc void @_Z7byValue8Callback.destroy(
// SPLIT-SAME:      ptr {{.*}}%[[FRAME:[0-9]+]])
// SPLIT-NEXT:  entry.destroy:
// SPLIT-NEXT:    %[[SLOT:.*]] = getelementptr inbounds nuw i8, ptr %[[FRAME]], i64 24
// SPLIT-NEXT:    call void @_ZN8CallbackD1Ev(ptr {{.*}}%[[SLOT]])
// SPLIT-NEXT:    call void @_ZdlPvm(ptr {{.*}}%[[FRAME]], i64 {{.*}}48)
// SPLIT-NEXT:    ret void

// When get_return_object_on_allocation_failure() returns early, the ramp still
// owns the parameter and destroys it before returning.
OnFailure allocFailure(Callback cb) {
  co_await std::suspend_always{};
  use(cb);
}

// CIR-LABEL: cir.func {{.*}}@_Z12allocFailure8Callback(
// CIR:         cir.if
// CIR:           %[[NULL:.*]] = cir.cmp(eq,
// CIR:           cir.if %[[NULL]] {
// CIR:             cir.call @_ZN9OnFailure12promise_type39get_return_object_on_allocation_failureEv()
// CIR-NEXT:        cir.store
// CIR-NEXT:        cir.call @_ZN8CallbackD1Ev(%{{[0-9]+}})
// CIR-NEXT:        cir.load
// CIR-NEXT:        cir.return
