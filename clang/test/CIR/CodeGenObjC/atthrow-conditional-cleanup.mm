// RUN: %clang_cc1 -triple arm64-apple-ios16.0.0 -fobjc-runtime=ios-16.0.0 \
// RUN:   -x objective-c++ -std=gnu++20 -fexceptions -fcxx-exceptions \
// RUN:   -fobjc-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s

// On an Objective-C @throw with no enclosing @try, a conditional cleanup, the
// destructor of a temporary built in one arm of `?:`, runs on the unwind path
// only if the temporary was built, as in classic codegen.

struct G { int id; G(int i); ~G(); };

void objcThrow(int k, id e) { (void)((k ? G(4).id : 0) + ({ @throw e; 0; })); }

// CHECK-LABEL: cir.func {{.*}}@_Z9objcThrowiP11objc_object(
// CHECK: cir.call exception @objc_exception_throw(
// CHECK: } unwind {
// CHECK-NEXT: %[[ACTIVE:.*]] = cir.load {{.*}} : !cir.ptr<!cir.bool>, !cir.bool
// CHECK-NEXT: cir.if %[[ACTIVE]] {
// CHECK-NEXT: cir.call @_ZN1GD1Ev(
