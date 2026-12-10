// RUN: %clang -fclangir -fclangir-function-devirt -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -emit-cir -S %s -o - 2>&1 | FileCheck %s

#include <functional>

// Positive test: local stateless lambda should be devirtualized.
int test_lambda_basic() {
  std::function<int(int)> fn = [](int x) { return x * 2; };
  return fn(21);
}
// CHECK-LABEL: cir.func {{.*}}@_Z17test_lambda_basicv
// The try_call to operator() should be replaced with a direct call
// to the lambda's operator() via bitcast, preserving the exception attribute.
// CHECK:         cir.cast bitcast
// CHECK-NEXT:    cir.call exception @_ZZ17test_lambda_basicvENK3$_0clEi
// The function body should end before the next cir.func.
// CHECK:         cir.return

// Negative test: std::function as a parameter (no local alloca).
int test_parameter(std::function<int(int)> fn) {
  return fn(21);
}
// Mangling note: std::function<int(int)> is `St8functionIFiiEE` under
// libstdc++ and `NSt3__18functionIFiiEEE` under libc++.  The regex below
// matches both.
// CHECK-LABEL: cir.func {{.*}}@_Z14test_parameter{{N?St(3__1)?}}8functionIFiiE{{E+}}
// The operator() should remain (not devirtualized).
// CHECK:         cir.call @_ZNK{{St(3__1)?}}8functionIFiiEEclEi

// Positive test: multiple calls to the same devirtualized function.
int test_multiple_calls() {
  std::function<int(int)> fn = [](int x) { return x + 1; };
  int a = fn(1);
  int b = fn(2);
  return a + b;
}
// CHECK-LABEL: cir.func {{.*}}@_Z19test_multiple_callsv
// Both calls should be devirtualized, preserving exception attribute.
// CHECK:         cir.call exception @_ZZ19test_multiple_callsvENK3$_0clEi
// CHECK:         cir.call exception @_ZZ19test_multiple_callsvENK3$_0clEi

// Positive test: capturing lambda (by value) should be devirtualized.
int test_capture_by_value() {
  int multiplier = 7;
  std::function<int(int)> fn = [multiplier](int x) { return x * multiplier; };
  return fn(6);
}
// CHECK-LABEL: cir.func {{.*}}@_Z21test_capture_by_valuev
// CHECK:         cir.cast bitcast
// CHECK-NEXT:    cir.call exception @_ZZ21test_capture_by_valuevENK3$_0clEi
// CHECK:         cir.return

// Positive test: capturing lambda (by reference) should be devirtualized.
int test_capture_by_ref() {
  int offset = 10;
  std::function<int(int)> fn = [&offset](int x) { return x + offset; };
  return fn(32);
}
// CHECK-LABEL: cir.func {{.*}}@_Z19test_capture_by_refv
// CHECK:         cir.cast bitcast
// CHECK-NEXT:    cir.call exception @_ZZ19test_capture_by_refvENK3$_0clEi
// CHECK:         cir.return

// Negative test: lambda too large for SBO (4 references = 32 bytes,
// exceeds both libstdc++'s 16-byte and libc++'s 24-byte SBO buffers).
int test_large_capture() {
  long a = 1, b = 2, c = 3, d = 4;
  std::function<int(int)> fn = [&a, &b, &c, &d](int x) {
    return x + a + b + c + d;
  };
  return fn(7);
}
// CHECK-LABEL: cir.func {{.*}}@_Z18test_large_capturev
// Large capture should NOT be devirtualized (heap-allocated, not SBO).
// CHECK:         cir.call exception @_ZNK{{St(3__1)?}}8functionIFiiEEclEi

// Tier-2 conservativeness patch 2: member-getter callable source.
// The callable is a member of an enclosing object and accessed through a
// cir.cast from `this` (not directly from a cir.alloca). Pre-patch
// `getCallableCXXRecord` returned nullptr because traceToAlloca bottomed
// out on the function argument (not an AllocaOp). Post-patch the static
// CIR pointer-to-record type identifies the callable, and devirt fires.
struct MemberGetterHandler {
  struct AddOne {
    int operator()(int x) const { return x + 1; }
  } m_callable;

  int dispatch(int x) {
    std::function<int(int)> fn = m_callable;
    return fn(x);
  }
};

int test_member_getter_callable() {
  MemberGetterHandler h;
  return h.dispatch(41);
}
// CHECK-LABEL: cir.func {{.*}}@_ZN19MemberGetterHandler8dispatchEi
// Direct call to the member functor's operator() (devirtualized), not
// the std::function's operator().
// CHECK:         cir.call exception @_ZNK19MemberGetterHandler6AddOneclEi
// CHECK-NOT:     cir.call exception @_ZNK{{St(3__1)?}}8functionIFiiEEclEi

// Positive test: a GENERIC lambda. Its operator() is a function template, so
// it is not among the closure type's methods and getLambdaCallOperator() hands
// back the uninstantiated pattern, which no emitted function corresponds to.
// The callee is the specialization the dispatch site instantiated.
int test_generic_lambda() {
  std::function<int(int)> fn = [](auto x) { return x * 3; };
  return fn(14);
}
// CHECK-LABEL: cir.func {{.*}}@_Z19test_generic_lambdav
// CHECK:         cir.call exception @_ZZ19test_generic_lambdavENK3$_0clIiEEDaT_
// CHECK-NOT:     cir.call exception @_ZNK{{St(3__1)?}}8functionIFiiEEclEi

// Positive test: the same shape spelled as a functor with a template
// operator() -- std::reference_wrapper and deduced-argument callables land
// here too.
struct TemplateFunctor {
  template <class T> int operator()(T x) const { return (int)x + 5; }
};

int test_template_functor() {
  std::function<int(int)> fn = TemplateFunctor{};
  return fn(6);
}
// CHECK-LABEL: cir.func {{.*}}@_Z21test_template_functorv
// CHECK:         cir.call exception @_ZNK15TemplateFunctorclIiEEiT_
// CHECK-NOT:     cir.call exception @_ZNK{{St(3__1)?}}8functionIFiiEEclEi
