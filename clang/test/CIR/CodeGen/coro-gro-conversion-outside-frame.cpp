// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android30 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android30 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -O1 -emit-llvm -disable-llvm-passes %s -o %t.ll
// RUN: FileCheck %s --check-prefix=LLVM --input-file=%t.ll

// When get_return_object() returns another type than the coroutine, the ramp
// converts the GRO when it returns, which can be after the coroutine ran to
// its end and freed its frame (an awaiter that resumes it inline). The slots
// the conversion writes, the return slot and the slot of the conversion's
// result in its synthetic try, must stay out of the coroutine frame, as the
// GRO does: classic CodeGen converts into the caller's sret memory.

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

struct resumer {
  bool await_ready() noexcept { return false; }
  void await_suspend(std::coroutine_handle<> h) noexcept { h.resume(); }
  void await_resume() noexcept {}
};

struct BigTask;
struct BigGro {
  long *slot;
  ~BigGro();
  operator BigTask();
};
struct BigTask {
  long *slot, a, b, c;
  struct promise_type {
    long value = 0;
    BigGro get_return_object() { return {&value}; }
    std::suspend_never initial_suspend() noexcept { return {}; }
    std::suspend_never final_suspend() noexcept { return {}; }
    void return_void() {}
    void unhandled_exception() {}
  };
};

BigTask converted(int x) { co_await resumer{}; }

// CIR-LABEL: cir.func coroutine {{.*}}@_Z9convertedi(
// CIR-DAG:     cir.alloca !rec_BigTask, {{.*}}["__retval", return_slot] {{{.*}}cir.coro_outside_frame}
// CIR-DAG:     cir.alloca !rec_BigGro, {{.*}}["__coro_gro", init] {{{.*}}cir.coro_outside_frame}
// CIR-DAG:     cir.alloca !rec_BigTask, {{.*}}["tmp.try.call.res"] {{{.*}}cir.coro_outside_frame}
// CIR:         cir.call exception @_ZN6BigGrocv7BigTaskEv(

// The return slot becomes the sret pointer; the call result's slot stays.
// LLVM-LABEL: define {{.*}}@_Z9convertedi(
// LLVM:         alloca %struct.BigTask, {{.*}}!coro.outside.frame
// LLVM:         invoke void @_ZN6BigGrocv7BigTaskEv(

// A conversion by a constructor with a by-value default argument that has a
// destructor: the argument's temporary is the conversion's own too, also for
// a task returned in registers.
struct Tmp {
  Tmp(int);
  ~Tmp();
};
struct SmallGro {
  long *slot;
  ~SmallGro();
};
struct SmallTask {
  long *slot;
  SmallTask(const SmallGro &g, Tmp t = Tmp(7));
  struct promise_type {
    long value = 0;
    SmallGro get_return_object() { return {&value}; }
    std::suspend_never initial_suspend() noexcept { return {}; }
    std::suspend_never final_suspend() noexcept { return {}; }
    void return_void() {}
    void unhandled_exception() {}
  };
};

SmallTask by_ctor(int x) { co_await resumer{}; }

// CIR-LABEL: cir.func coroutine {{.*}}@_Z7by_ctori(
// CIR-DAG:     cir.alloca !rec_SmallTask, {{.*}}["__retval", return_slot] {{{.*}}cir.coro_outside_frame}
// CIR-DAG:     cir.alloca !rec_Tmp, {{.*}} {{{.*}}cir.coro_outside_frame}
// CIR:         cir.call {{.*}}@_ZN9SmallTaskC1ERK8SmallGro3Tmp(
