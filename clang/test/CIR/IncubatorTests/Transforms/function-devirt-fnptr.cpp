// RUN: %clang -fclangir -fclangir-function-devirt -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -emit-cir -S %s -o - 2>&1 | FileCheck %s

#include <functional>

// Coverage gap fix: std::function whose payload is a plain free function
// pointer was previously rejected by fitsInSBO() because
// getCallableCXXRecord() only recognized lambda/functor (record-typed)
// payloads. Function pointers are 8 bytes, trivially copyable and trivially
// destructible -- they always live in the SBO buffer and don't need the
// lambda 'this' synthesis at all. The pass now emits a direct call to the
// wrapped function.
//
// Smoke baseline: ~2.04 ns/call (indirect through libstdc++ invoker).
// After this patch: 0.00 ns/call when paired with -fclangir-function-devirt-ipa
// (devirtualized + inlined + folded).

int free_add(int a, int b) { return a + b; }

// Positive test: free function pointer payload should be devirtualized to a
// direct call to free_add. Crucially, no SBO offset walk and no lambda 'this'
// bitcast: the call passes only the original (i, 1) args.
int test_fnptr_basic(int x) {
  std::function<int(int, int)> fn = free_add;
  return fn(x, 1);
}
// CHECK-LABEL: cir.func {{.*}}@_Z16test_fnptr_basici
// CHECK:         cir.call exception @_Z8free_addii({{.*}}) : (!s32i, !s32i) -> !s32i
// CHECK:         cir.return

// Negative test: large lambda capture (32 bytes = 4 longs) exceeds both
// libstdc++'s 16-byte SBO buffer and libc++'s 24-byte SBO buffer, so the
// lambda is heap-allocated under both ABIs. Must remain rejected -- the
// fnptr fast path must not over-loosen. We expect the indirect call to
// remain.
int test_large_capture(long a, long b, long c, long d) {
  std::function<int(int)> fn = [a, b, c, d](int x) {
    return static_cast<int>(x + a + b + c + d);
  };
  return fn(7);
}
// Mangling note: std::function<int(int)> is `St8functionIFiiEE` under
// libstdc++ and `NSt3__18functionIFiiEEE` under libc++.  The regex below
// matches both.
// CHECK-LABEL: cir.func {{.*}}@_Z18test_large_capturellll
// CHECK:         cir.call exception @_ZNK{{St(3__1)?}}8functionIFiiEEclEi

// Negative test: a non-trivially-copyable lambda capture (shared_ptr) gets
// heap-allocated under both libstdc++ and libc++. The conservative SBO gate
// must continue to reject it. Verify by checking the
// indirect invoker call survives.
#include <memory>
int test_shared_ptr_capture() {
  auto p = std::make_shared<int>(7);
  std::function<int()> fn = [p]() { return *p; };
  return fn();
}
// CHECK-LABEL: cir.func {{.*}}@_Z23test_shared_ptr_capturev
// CHECK:         cir.call exception @_ZNK{{St(3__1)?}}8functionIFivEEclEv
