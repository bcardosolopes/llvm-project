// A catch is ended once on each path out of a handler for a class type.
// FlattenCFG added a second `__cxa_end_catch` on three paths: at a handler's
// end when the handler scope's `cir.lifetime.end` markers (-O1 and above)
// followed CIRGen's own call; on an early exit when a nested try had split
// that call off into a `cir.try_call`; and on an early exit through an
// enclosing cleanup, where the end marker became a call FlattenCFG did not
// recognize. The second call ended the enclosing handler's exception: a
// rethrow after it called `std::terminate`.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s

struct E { virtual ~E(); };
struct G { G(int); ~G(); };
void thr();
void thrE();
void maybe();
bool cond();

void rethrowAfterInner() {
  try {
    thr();
  } catch (int) {
    try {
      thrE();
    } catch (E &) {
    }
    throw;
  }
}

// The normal path from the inner handler reaches the rethrow through one
// `__cxa_end_catch`.
// CHECK-LABEL: define {{.*}}@_Z17rethrowAfterInnerv(
// CHECK: call ptr @__cxa_begin_catch(
// CHECK: call ptr @__cxa_begin_catch(
// CHECK-NEXT: store ptr
// CHECK-NEXT: invoke void @__cxa_end_catch()
// CHECK-NEXT: to label %[[NEXT:[0-9]+]] unwind
// CHECK: {{^}}[[NEXT]]:
// CHECK-NEXT: call void @llvm.lifetime.end.p0(
// CHECK-NEXT: br label %[[RETHROW:[0-9]+]]
// CHECK: {{^}}[[RETHROW]]:
// CHECK-NEXT: invoke void @__cxa_rethrow()

void gotoOut() {
  try {
    thr();
  } catch (int) {
    try {
      thrE();
    } catch (const E &) {
      try {
        maybe();
        if (cond())
          goto out;
      } catch (long) {
      }
    }
  out:
    throw;
  }
}

// The goto from the inner handler ends its catch once, then rethrows. It
// ends the catch after the try it leaves, so that a throw from
// `__cxa_end_catch` does not reach that try's `catch (long)`.
// CHECK-LABEL: define {{.*}}@_Z7gotoOutv(
// CHECK: %[[COND:[0-9]+]] = invoke noundef i1 @_Z4condv()
// CHECK: br i1 %[[COND]], label %[[GOTO:[0-9]+]], label
// CHECK: {{^}}[[GOTO]]:
// CHECK-NOT: {{^[0-9]+:|__cxa_end_catch}}
// CHECK: br label %[[END:[0-9]+]]
// CHECK: {{^}}[[END]]:
// CHECK-NOT: {{^[0-9]+:}}
// CHECK: invoke void @__cxa_end_catch()
// CHECK-NEXT: to label %[[AFTER:[0-9]+]] unwind
// CHECK: {{^}}[[AFTER]]:
// CHECK-NOT: {{^[0-9]+:|__cxa_end_catch}}
// CHECK: br label %[[RETHROW2:[0-9]+]]
// CHECK: {{^}}[[RETHROW2]]:
// CHECK-NEXT: invoke void @__cxa_rethrow()

void returnAfterScope() {
  G g(1);
  {
    G t(2);
    maybe();
  }
  try {
    thrE();
  } catch (E &) {
    if (cond())
      return;
  }
}
void after() {}

// Three ends of the catch: on the unwind path of `cond()`, on the return and
// at the handler's end.
// CHECK-LABEL: define {{.*}}@_Z16returnAfterScopev(
// CHECK-COUNT-3: @__cxa_end_catch()
// CHECK-NOT: @__cxa_end_catch()
// CHECK-LABEL: define {{.*}}@_Z5afterv(
