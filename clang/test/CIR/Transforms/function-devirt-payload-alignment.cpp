// A callable more aligned than std::function's inline buffer is heap-stored
// (libc++ __use_small_storage, libstdc++ __stored_locally), so its operator()
// must not be called on the buffer. A 16-aligned capture fits the size but
// not the alignment.
//
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-function-devirt-ipa \
// RUN:   -fclangir-emit-pass-remarks \
// RUN:   -Rpass=cir-function-devirt -Rpass-missed=cir-function-devirt \
// RUN:   -std=c++17 -emit-cir -S %s -o /dev/null 2>&1 | FileCheck %s

#include <functional>

struct alignas(16) Pair { long a, b; };

long local(Pair p) {
  std::function<long()> f = [p]() { return p.a + p.b; };
  return f();
}

static long callit(std::function<long()> f) { return f(); }
long param(Pair p) { return callit([p]() { return p.a * p.b; }); }

// CHECK-DAG: remark: rejected: callable does not fit in SBO
// CHECK-DAG: remark: rejected (IPA): callable does not fit in SBO
// CHECK-NOT: remark: devirtualized std::function call
// CHECK-NOT: remark: function devirt: redirected to specialized callee
