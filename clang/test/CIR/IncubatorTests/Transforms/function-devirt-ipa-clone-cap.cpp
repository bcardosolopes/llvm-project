// Verify that the IPA function-devirt clone budget caps the number of
// specialized clones created per original callee.
//
// We force the per-function cap down to 2 and call invoke_func with five
// distinct lambdas. Only two specializations may be emitted; the remaining
// three call sites must keep calling the original invoke_func indirectly
// (i.e. NOT through a `.devirt.` clone).
//
// RUN: %clang -fclangir -fclangir-function-devirt-ipa \
// RUN:   -fclangir-function-devirt-ipa-clone-budget=2 \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions \
// RUN:   -emit-cir -S %s -o - 2>&1 | FileCheck %s

#include <functional>

static int invoke_func(std::function<int()> f) { return f(); }

int test_clone_cap() {
  std::function<int()> f0 = []() { return 1; };
  std::function<int()> f1 = []() { return 2; };
  std::function<int()> f2 = []() { return 3; };
  std::function<int()> f3 = []() { return 4; };
  std::function<int()> f4 = []() { return 5; };
  return invoke_func(f0) + invoke_func(f1) + invoke_func(f2) +
         invoke_func(f3) + invoke_func(f4);
}

// At most TWO specialized clones must be emitted for invoke_func.
// Mangling note: std::function<int()> is `St8functionIFivEE` under libstdc++
// and `NSt3__18functionIFivEEE` under libc++.  The regex below matches both.
// CHECK-COUNT-2: cir.func {{.*}}@_ZL11invoke_func{{N?St(3__1)?}}8functionIFivE{{E+}}.devirt.
// CHECK-NOT:     cir.func {{.*}}@_ZL11invoke_func{{N?St(3__1)?}}8functionIFivE{{E+}}.devirt.

// In the caller, we should still see the original invoke_func being
// called for the call sites that exceeded the budget.
// CHECK-LABEL: cir.func {{.*}}@_Z14test_clone_capv
// CHECK:         @_ZL11invoke_func{{N?St(3__1)?}}8functionIFivE{{E+}}
