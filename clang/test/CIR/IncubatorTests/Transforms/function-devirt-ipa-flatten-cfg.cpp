// Smoke test for the std::function IPA devirt path through FlattenCFG.
//
// Bug7: when `-fclangir-function-devirt-ipa` replaced an operator() call
// inside a synthetic-try sharing group, FlattenCFG asserted
// "expected prior representative cleanup for shared synthetic try"
// because the cleanup region and `cir.share_synthetic_cleanup` marker
// weren't transferred to the replacement call. Fix: introduce
// `transferSyntheticTryState` and call it at every devirt rewrite that
// produces a `cir.try_call` (helper builder for `cir.call exception`).
//
// The original failing TU is preserved at:
//   optimization-implementation/cir-bug-repros/bug7-flatten-cfg-trying-pads-ipa
// The minimal pattern below exercises the same IPA rewrite path. The
// asserts-enabled `-c` build (driving full lowering through FlattenCFG)
// is the actual regression check; we don't FileCheck the IR shape
// (already covered by function-devirt-ipa.cpp).
//
// RUN: %clang -fclangir -fclangir-function-devirt-ipa -std=c++17 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -c -o %t.o %s
// RUN: ls %t.o

#include <functional>
#include <string>

void consume(const std::string &, int);

// Devirtualizable callee: only operator() and the implicit dtor on `f`.
// Calling operator() with a non-trivially-destructible return type and
// passing the result into another throwing call exercises the
// devirt-IPA -> FlattenCFG synthetic-try interaction.
static int call_then_consume(std::function<std::string()> f, int x) {
  consume(f(), x);
  return x;
}

int test_bug7_smoke() {
  std::function<std::string()> f = []() -> std::string { return "hello"; };
  return call_then_consume(f, 42);
}
