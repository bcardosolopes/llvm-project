// RUN: %clang -fclangir -fclangir-function-devirt-ipa -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -emit-cir -S %s -o - 2>&1 | FileCheck %s

#include <functional>

// --- Positive test: interprocedural devirtualization ---
// invoke_func only calls operator() on its std::function parameter,
// so when the caller constructs the std::function from a known lambda,
// the pass should clone invoke_func and devirtualize the operator() call.
static int invoke_func(std::function<int()> f) {
  return f();
}

int test_ipa_basic() {
  std::function<int()> f = []() { return 42; };
  return invoke_func(f);
}

// --- Positive test: capturing lambda ---
static int invoke_with_capture(std::function<int()> f) {
  return f();
}

int test_ipa_capture() {
  int x = 7;
  std::function<int()> f = [x]() { return x; };
  return invoke_with_capture(f);
}

// --- Negative test: callee stores the std::function (not devirtualizable) ---
static std::function<int()> stored_func;
static int invoke_and_store(std::function<int()> f) {
  stored_func = f; // Stores the parameter -- escapes!
  return f();
}

int test_ipa_stored() {
  std::function<int()> f = []() { return 99; };
  return invoke_and_store(f);
}

// --- Negative test: callee passes parameter to another function ---
static int forward_func(std::function<int()> f) {
  return invoke_func(f);
}

int test_ipa_forwarded() {
  std::function<int()> f = []() { return 55; };
  return forward_func(f);
}

// The specialized clone for invoke_func should contain a direct call
// to the lambda's operator().
// Mangling note: std::function<int()> is `St8functionIFivEE` under libstdc++
// and `NSt3__18functionIFivEEE` under libc++ (the inline `__1` namespace and
// the surrounding `N…E` adds one trailing `E`). The regex below matches both.
// CHECK: cir.func {{.*}}@_ZL11invoke_func{{N?St(3__1)?}}8functionIFivE{{E+}}.devirt._ZZ14test_ipa_basicvENK3$_0clEv
// CHECK:   cir.call @_ZZ14test_ipa_basicvENK3$_0clEv

// The caller should call the specialized clone (via try_call or call).
// CHECK-LABEL: cir.func {{.*}}@_Z14test_ipa_basicv
// CHECK:         @_ZL11invoke_func{{N?St(3__1)?}}8functionIFivE{{E+}}.devirt._ZZ14test_ipa_basicvENK3$_0clEv

// The specialized clone for invoke_with_capture should contain a direct call.
// CHECK: cir.func {{.*}}@_ZL19invoke_with_capture{{N?St(3__1)?}}8functionIFivE{{E+}}.devirt._ZZ16test_ipa_capturevENK3$_0clEv
// CHECK:   cir.call @_ZZ16test_ipa_capturevENK3$_0clEv

// The caller should call the specialized clone.
// CHECK-LABEL: cir.func {{.*}}@_Z16test_ipa_capturev
// CHECK:         @_ZL19invoke_with_capture{{N?St(3__1)?}}8functionIFivE{{E+}}.devirt._ZZ16test_ipa_capturevENK3$_0clEv

// The stored test should NOT be devirtualized (callee stores the parameter).
// CHECK-LABEL: cir.func {{.*}}@_Z15test_ipa_storedv
// CHECK-NOT:     invoke_and_store{{.*}}.devirt

// The forwarded test should NOT be devirtualized (callee passes to another fn).
// CHECK-LABEL: cir.func {{.*}}@_Z18test_ipa_forwardedv
// CHECK-NOT:     forward_func{{.*}}.devirt
