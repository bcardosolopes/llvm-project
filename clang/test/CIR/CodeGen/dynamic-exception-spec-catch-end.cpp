// RUN: %clang_cc1 -std=c++14 -triple aarch64-none-linux-android28 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,MAYTHROW
// RUN: %clang_cc1 -std=c++14 -triple aarch64-none-linux-android28 \
// RUN:   -fcxx-exceptions -fexceptions -fassume-nothrow-exception-dtor \
// RUN:   -fclangir -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -std=c++14 -triple aarch64-none-linux-android28 -Oz \
// RUN:   -mconstructor-aliases -mrelocation-model pic -pic-level 2 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,MAYTHROW

// A catch handler in a function with a dynamic exception specification. The
// handler of `catch (...)`, or of a class whose destructor may throw, ends
// with a call of __cxa_end_catch that may throw. With the filter scope of the
// specification innermost, CIRGen threaded that call onto the handler's own
// try, which replaced the try's last handler with the filter handler. When
// that was the user's `catch (...)` being emitted, CIRGen used its freed ops
// and failed an assertion. Under -fassume-nothrow-exception-dtor the call
// cannot throw and CIRGen never took that path.

struct E {
  E();
  E(const E &);
  ~E() noexcept(false);
};
struct D {
  D();
  ~D();
};
void f();
void g();
void h();

// CHECK-LABEL: define {{.*}} @_Z9catch_allv()
// CHECK: call ptr @__cxa_begin_catch
// CHECK: invoke void @_Z1gv()
// CHECK: {{call|invoke}} void @__cxa_end_catch()
void catch_all() throw(int) {
  try {
    f();
  } catch (...) {
    g();
  }
}

// CHECK-LABEL: define {{.*}} @_Z10empty_specv()
// CHECK: call ptr @__cxa_begin_catch
// CHECK: invoke void @_Z1gv()
// CHECK: {{call|invoke}} void @__cxa_end_catch()
void empty_spec() throw() {
  try {
    f();
  } catch (...) {
    g();
  }
}

// Both handlers keep their own bodies.
// CHECK-LABEL: define {{.*}} @_Z12two_handlersv()
// CHECK-DAG: invoke void @_Z1gv()
// CHECK-DAG: invoke void @_Z1hv()
// CHECK: ret void
void two_handlers() throw(int) {
  try {
    f();
  } catch (E &) {
    g();
  } catch (...) {
    h();
  }
}

// The end of the first handler ends the catch before the second try runs.
// CHECK-LABEL: define {{.*}} @_Z9two_triesv()
// CHECK: catch ptr null
// CHECK: call void @__cxa_end_catch()
// CHECK: invoke void @_Z1gv()
void two_tries() throw(int) {
  try {
    f();
  } catch (...) {
  }
  try {
    g();
  } catch (E &) {
  }
}

// With a local in scope the filter is not innermost, so the call is still
// threaded onto the try. An exception from the end of the first handler
// unwinds to a landing pad that only destroys `d`, not to the second try's
// handler.
// CHECK-LABEL: define {{.*}} @_Z15two_tries_localv()
// CHECK: catch ptr null
// CHECK: {{call|invoke}} void @__cxa_end_catch()
// MAYTHROW-NEXT: to label %{{[0-9]+}} unwind label %[[EC:[0-9]+]]
// MAYTHROW: {{^}}[[EC]]:
// MAYTHROW-NEXT: landingpad
// MAYTHROW-NEXT: cleanup
// CHECK: invoke void @_Z1gv()
void two_tries_local() throw(int) {
  D d;
  try {
    f();
  } catch (...) {
  }
  try {
    g();
  } catch (E &) {
  }
}
