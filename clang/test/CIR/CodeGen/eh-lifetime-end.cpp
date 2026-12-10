// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fcxx-exceptions \
// RUN:   -fexceptions -O2 -disable-llvm-passes -fclangir -emit-llvm \
// RUN:   -mllvm -cir-eh-lifetime-markers %s -o %t.on.ll
// RUN: FileCheck --check-prefix=ON --input-file=%t.on.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fcxx-exceptions \
// RUN:   -fexceptions -O2 -disable-llvm-passes -fclangir -emit-llvm \
// RUN:   %s -o %t.off.ll
// RUN: FileCheck --check-prefix=OFF --input-file=%t.off.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fcxx-exceptions \
// RUN:   -fexceptions -O2 -disable-llvm-passes -fclangir -emit-llvm \
// RUN:   -mllvm -cir-eh-lifetime-markers \
// RUN:   -mllvm -cir-eh-lifetime-markers-temporaries %s -o %t.temps.ll
// RUN: FileCheck --check-prefix=TEMPS --input-file=%t.temps.ll %s

// With -cir-eh-lifetime-markers, a coroutine's local variable also has its
// lifetime ended on the exceptional paths out of its scope, as in classic
// CodeGen, in a landing pad that exists anyway, so the frame does not keep it.
// The marker never makes a call an invoke or a pad of its own. Outside
// coroutines nothing changes. -cir-eh-lifetime-markers-temporaries does the
// same for a coroutine's temporary. Without the keys no landing pad ends a
// lifetime.

struct G {
  ~G();
};
int fill(char *, int);
void sink(const char *);

// A buffer live across two calls that may throw, inside the scope of an
// object with a destructor: the calls share one landing pad.
void buffer(int x) {
  G g;
  char buf[100];
  fill(buf, x);
  sink(buf);
}

// Outside a coroutine the landing pad is as without the key.
// ON-LABEL: define {{.*}}@_Z6bufferi(
// ON:         landingpad
// ON-NOT:     @llvm.lifetime.end
// ON:         resume

// OFF-LABEL: define {{.*}}@_Z6bufferi(
// OFF:         landingpad
// OFF-NOT:     @llvm.lifetime.end
// OFF:         resume

// A lifetime marker alone needs no landing pad: the call stays a call.
void marker_only(int x) {
  char buf[100];
  fill(buf, x);
}

// ON-LABEL: define {{.*}}@_Z11marker_onlyi(
// ON-NOT:     invoke
// ON:         call {{.*}}@_Z4fillPci(
// ON-NOT:     landingpad
// ON:         ret void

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
struct T {
  T(int);
  ~T();
};
int take(const T &);
int format(char *buf, unsigned size, int x);
void log(const char *buf);
void ext();

// A coroutine formats into a large buffer before its suspend; the calls'
// landing pad, which exists for the coroutine's unhandled_exception, ends the
// buffer's lifetime, so the buffer stays out of the frame.
Task coro(int x) {
  if (x) {
    char buf[10000];
    format(buf, sizeof buf, x);
    log(buf);
  }
  co_await always{};
  ext();
}

// ON-LABEL: define {{.*}}@_Z4coroi(
// ON:         %[[CBUF:[0-9]+]] = alloca [10000 x i8]
// ON:         invoke {{.*}}@_Z6formatPcji(
// ON-NEXT:      to label %{{[0-9]+}} unwind label %[[CPAD:[0-9]+]]
// ON:       [[CPAD]]:
// ON-NEXT:    landingpad
// ON-NOT:     br label
// ON:         call void @llvm.lifetime.end.p0(ptr %[[CBUF]])

// OFF-LABEL: define {{.*}}@_Z4coroi(
// OFF:         %[[CBUF:[0-9]+]] = alloca [10000 x i8]
// OFF-NOT:     call void @llvm.lifetime.end.p0(ptr %[[CBUF]])
// OFF:         invoke {{.*}}@_Z6formatPcji(
// OFF:         call void @llvm.lifetime.end.p0(ptr %[[CBUF]])
// OFF-NOT:     call void @llvm.lifetime.end.p0(ptr %[[CBUF]])
// OFF:       }

// A temporary live across a call that may throw, in a coroutine.
Task coro_temp(int x) {
  int r = take(T(x)) + format(nullptr, 0, x);
  co_await always{};
  ext();
}

// TEMPS-LABEL: define {{.*}}@_Z9coro_tempi(
// TEMPS:         invoke void @_ZN1TC1Ei(ptr {{.*}}%[[TMP:[0-9]+]],
// TEMPS:         landingpad
// TEMPS:         landingpad
// TEMPS-NOT:     resume
// TEMPS:         call void @_ZN1TD1Ev(ptr {{.*}}%[[TMP]])
// TEMPS-NOT:     resume
// TEMPS:         call void @llvm.lifetime.end.p0(ptr %[[TMP]])

// ON-LABEL: define {{.*}}@_Z9coro_tempi(
// ON:         invoke void @_ZN1TC1Ei(ptr {{.*}}%[[TMP:[0-9]+]],
// ON:         call void @_ZN1TD1Ev(ptr {{.*}}%[[TMP]])
// ON-NEXT:    call void @llvm.lifetime.end.p0(ptr %[[TMP]])
// ON-NOT:     call void @llvm.lifetime.end.p0(ptr %[[TMP]])
// ON:       }
