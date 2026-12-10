// Verify that function-devirt's applied/missed remarks are routed through the
// canonical cir::emitOptimizationRemark{,Missed} helpers, so they:
//   * carry the `cir-function-devirt` pass name and are filterable by
//     -Rpass=/-Rpass-missed=, and
//   * are gated by -fclangir-emit-pass-remarks (no unconditional stderr noise).
//
// A small stateless lambda is devirtualized (applied remark). A lambda whose
// captures are too large for the std::function SBO is rejected (missed remark).
//
// With the flag on (and -Rpass[-missed]=cir-function-devirt) both remarks
// surface, tagged with the pass name.
// RUN: %clang -fclangir -fclangir-function-devirt \
// RUN:   -fclangir-emit-pass-remarks \
// RUN:   -Rpass=cir-function-devirt -Rpass-missed=cir-function-devirt \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=LOUD
//
// Without -fclangir-emit-pass-remarks (and without -Rpass), the previously
// unconditional raw remarks are gone.
// RUN: %clang -fclangir -fclangir-function-devirt \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=SILENT --allow-empty

#include <functional>

// Applied: local stateless lambda is devirtualized.
int test_lambda_basic() {
  std::function<int(int)> fn = [](int x) { return x * 2; };
  return fn(21);
}

// Missed: capture too large for the SBO (4 by-ref longs = 32 bytes, exceeds
// libstdc++'s 16-byte and libc++'s 24-byte SBO buffers).
int test_large_capture() {
  long a = 1, b = 2, c = 3, d = 4;
  std::function<int(int)> fn = [&a, &b, &c, &d](int x) {
    return x + a + b + c + d;
  };
  return fn(7);
}

// LOUD-DAG: remark: devirtualized std::function call{{.*}}-Rpass=cir-function-devirt
// LOUD-DAG: remark: rejected: callable does not fit in SBO{{.*}}-Rpass-missed=cir-function-devirt

// SILENT-NOT: devirtualized std::function call
// SILENT-NOT: rejected: callable does not fit in SBO
// SILENT-NOT: function-devirt: rejected
