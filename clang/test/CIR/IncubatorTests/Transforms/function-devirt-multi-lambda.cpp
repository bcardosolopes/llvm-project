// RUN: %clang -fclangir -fclangir-function-devirt -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -emit-cir -S %s -o - 2>&1 | FileCheck %s

#include <functional>

// Regression test: multiple std::function variables in the same function,
// each assigned a different lambda, must devirtualize to the CORRECT lambda.
// A prior bug caused all devirtualized calls to target the first lambda's
// operator() (lambda ordinal 0) due to createMangleContext() resetting the
// anonymous struct ID counter.

int test_multi_lambda() {
  std::function<int(int)> f0 = [](int x) { return x + 1; };
  std::function<int(int)> f1 = [](int x) { return x * 2; };
  return f0(21) + f1(21);
}
// CHECK-LABEL: cir.func {{.*}}@_Z17test_multi_lambdav
// f0 must call lambda $_0's operator():
// CHECK:         cir.cast bitcast
// CHECK-NEXT:    cir.call exception @_ZZ17test_multi_lambdavENK3$_0clEi
// f1 must call lambda $_1's operator() (NOT $_0):
// CHECK:         cir.cast bitcast
// CHECK-NEXT:    cir.call exception @_ZZ17test_multi_lambdavENK3$_1clEi
// CHECK:         cir.return

// Four lambdas: verify each resolves to the correct ordinal.
int test_four_lambdas() {
  std::function<int(int)> f0 = [](int x) { return x + 1; };
  std::function<int(int)> f1 = [](int x) { return x * 2; };
  std::function<int(int)> f2 = [](int x) { return x + 3; };
  std::function<int(int)> f3 = [](int x) { return x * 4; };
  return f0(1) + f1(1) + f2(1) + f3(1);
}
// CHECK-LABEL: cir.func {{.*}}@_Z17test_four_lambdasv
// CHECK:         cir.call exception @_ZZ17test_four_lambdasvENK3$_0clEi
// CHECK:         cir.call exception @_ZZ17test_four_lambdasvENK3$_1clEi
// CHECK:         cir.call exception @_ZZ17test_four_lambdasvENK3$_2clEi
// CHECK:         cir.call exception @_ZZ17test_four_lambdasvENK3$_3clEi
