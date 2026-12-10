// The operand of a throw sits in a cleanup scope that frees the exception
// object if the operand throws, inside the synthetic try that runs the
// function's cleanups. FlattenCFG chained that scope's cleanup to the
// nearest enclosing cleanup scope, the one around `b`'s construction that
// destroys only `a`, past the try: `~G` for `b` never ran when `hh` threw.
// A cleanup scope in the body of a try now resumes into the try.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s

struct G { int id; G(int i); ~G(); };
unsigned hh(int k);

void twoLocals(int k) {
  G a(1);
  G b(2);
  throw hh(k);
}

// The landing pad of `hh` frees the exception object, then reaches the
// block that destroys `b` and `a`.
// CHECK-LABEL: define {{.*}}@_Z9twoLocalsi(
// CHECK: {{call|invoke}} void @_ZN1GC1Ei(ptr {{.*}}%[[B:[0-9a-z.]+]], i32 noundef 2)
// CHECK: invoke {{.*}}@_Z2hhi(
// CHECK-NEXT: to label %{{.*}} unwind label %[[PAD:[0-9a-z.]+]]
// CHECK: {{^}}[[PAD]]:
// CHECK: call void @__cxa_free_exception(
// CHECK-NEXT: br label %[[NEXT:[0-9a-z.]+]]
// CHECK: {{^}}[[NEXT]]:
// CHECK-NOT: {{^[0-9a-z._]+:}}
// CHECK: call void @_ZN1GD1Ev(ptr {{.*}}%[[B]])
