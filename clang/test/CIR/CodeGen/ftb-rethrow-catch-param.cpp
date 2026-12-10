// The implicit rethrow at the end of a handler of a constructor's or
// destructor's function-try-block is emitted as `throw;` is, so its unwind
// path runs the handler's cleanups. ClangIR emitted a bare rethrow, and a
// catch parameter caught by value was never destroyed.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s

struct E { E(const E &); ~E(); };
void thr();
struct S { S(); };
S::S() try { thr(); } catch (E e) { }

// The landing pad of the rethrow destroys `e`, then ends the catch.
// CHECK-LABEL: define {{.*}}@_ZN1SC2Ev(
// CHECK: invoke void @__cxa_rethrow()
// CHECK-NEXT: to label %{{[0-9]+}} unwind label %[[PAD:[0-9]+]]
// CHECK: {{^}}[[PAD]]:
// CHECK-NEXT: landingpad
// CHECK-NOT: {{^[0-9]+:}}
// CHECK: call void @_ZN1ED1Ev(
// CHECK-NEXT: invoke void @__cxa_end_catch()
