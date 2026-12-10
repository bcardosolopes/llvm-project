// std::function's invoker converts its arguments to the callable's parameter
// types. The direct call passes the invoke's operands unchanged, so a callable
// whose parameter types differ (int -> long here) must be left alone.
//
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-emit-pass-remarks \
// RUN:   -Rpass=cir-function-devirt -Rpass-missed=cir-function-devirt \
// RUN:   -std=c++17 -emit-cir -S %s -o /dev/null 2>&1 | FileCheck %s

#include <functional>

long widen(int x) {
  std::function<long(int)> f = [](long y) { return y; };
  return f(x);
}

int same(int x) {
  std::function<int(int)> f = [](int y) { return y + 1; };
  return f(x);
}

// CHECK-DAG: remark: rejected: invoke operands do not match the callable's signature
// CHECK-DAG: remark: devirtualized std::function call
