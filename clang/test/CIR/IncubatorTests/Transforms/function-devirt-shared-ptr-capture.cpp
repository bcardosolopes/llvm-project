// RUN: %clang -fclangir -fclangir-function-devirt -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -emit-cir -S %s -o - 2>&1 | FileCheck %s

// libc++'s std::function uses a fundamentally different SBO layout
// (`__function::__alloc_func` with direct member storage) — the
// `_M_functor:_Any_data` array-in-union pattern this test regression-checks
// is specific to libstdc++, so the codegen path under test (`get_member` chain
// + `array_to_ptrdecay`) does not appear on libc++.  The bug being verified
// here cannot exist on libc++; skip on Darwin (which defaults to libc++).
// UNSUPPORTED: system-darwin

#include <functional>

// Regression test for libstdc++ SBO offset bug.
// The function-devirt pass previously bitcast the std::function* directly
// to the lambda*, assuming the SBO buffer was at offset 0. This was wrong
// for libstdc++, where the layout is:
//   std::function -> _Function_base -> _M_functor:_Any_data -> _M_pod_data[16]
// The SBO buffer (_M_pod_data) lives within the _Any_data union.
// Reading from the wrong offset returned garbage from other union members.
//
// This test verifies that the SBO buffer is correctly accessed via:
//   1. get_member to access the base class _Function_base
//   2. get_member to access _M_functor (_Any_data) within _Function_base
//   3. get_member to access _M_pod_data within the _Any_data union
//   4. array_to_ptrdecay to decay the array pointer (the fix)
//   5. bitcast to the lambda type
int test_int_capture() {
  int x = 42;
  std::function<int()> f = [x]() { return x; };
  return f();
}
// CHECK-LABEL: cir.func {{.*}}@_Z16test_int_capturev
// The call to f() should be devirtualized. Look for:
// - get_member operations to navigate the nested structure
// - array_to_ptrdecay to decay the SBO buffer array pointer (the fix)
// - bitcast to the lambda closure type
// - direct call to the lambda's operator()
// CHECK:         cir.get_member
// CHECK:         cir.cast array_to_ptrdecay
// CHECK:         cir.cast bitcast
// CHECK:         cir.call exception @_ZZ16test_int_capturevENK3$_0clEv
