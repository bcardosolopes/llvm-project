// In a noexcept function, an exception thrown or rethrown from a handler
// that leaves the function calls std::terminate, as classic codegen does with
// a terminate landing pad. It must not reach a landing pad that resumes.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-ogcg.ll
// RUN: FileCheck --input-file=%t-ogcg.ll %s

int mt(int x);
void tr(int);
struct G { G(); ~G(); };

int rethrowAll(int p) noexcept {
  int r = 0;
  try { r = mt(p); } catch (...) { throw; }
  return r;
}

int throwNew(int p) noexcept {
  int r = 0;
  try { r = mt(p); } catch (int) { throw 7; }
  return r;
}

int handlerLocal(int p) noexcept {
  int r = 0;
  try { r = mt(p); } catch (...) { G g; tr(1); }
  return r;
}

int nestedCaught(int p) noexcept {
  int r = 0;
  try {
    try { r = mt(p); } catch (...) { throw; }
  } catch (int) { tr(2); }
  return r;
}

int handlerNested(int p) noexcept {
  int r = 0;
  try { r = mt(p); } catch (...) {
    try { r = mt(p); } catch (...) { throw; }
  }
  return r;
}

int mayThrow(int p) {
  int r = 0;
  try { r = mt(p); } catch (...) { throw; }
  return r;
}

// CHECK-LABEL: define {{.*}}@_Z10rethrowAlli(
// CHECK: invoke void @__cxa_rethrow()
// CHECK-NEXT: to label %{{.*}} unwind label %[[T1:[a-z0-9.]+]]
// CHECK: [[T1]]:
// CHECK-NEXT: landingpad { ptr, i32 }
// CHECK-NEXT: catch ptr null
// CHECK-NOT: resume
// CHECK: call void @__clang_call_terminate(
// CHECK-NOT: resume
// CHECK: {{^}$}}

// CHECK-LABEL: define {{.*}}@_Z8throwNewi(
// CHECK: invoke void @__cxa_throw(
// CHECK-NEXT: to label %{{.*}} unwind label %[[T2:[a-z0-9.]+]]
// CHECK: [[T2]]:
// CHECK-NEXT: landingpad { ptr, i32 }
// CHECK-NEXT: catch ptr null
// CHECK-NOT: resume
// CHECK: {{^}$}}

// The handler's calls, __cxa_end_catch included, also terminate: nothing in
// the function resumes.
// CHECK-LABEL: define {{.*}}@_Z12handlerLocali(
// CHECK-NOT: resume
// CHECK: invoke void @_Z2tri(i32 noundef 1)
// CHECK-NEXT: to label %{{.*}} unwind label %[[T3:[a-z0-9.]+]]
// CHECK-NOT: resume
// CHECK: [[T3]]:
// CHECK-NEXT: landingpad { ptr, i32 }
// CHECK-NEXT: catch ptr null
// CHECK-NOT: resume
// CHECK: {{^}$}}

// A rethrow that an enclosing try of the same function catches reaches it.
// CHECK-LABEL: define {{.*}}@_Z12nestedCaughti(
// CHECK: invoke void @__cxa_rethrow()
// CHECK-NEXT: to label %{{.*}} unwind label %[[T4:[a-z0-9.]+]]
// CHECK: [[T4]]:
// CHECK-NEXT: landingpad { ptr, i32 }
// CHECK: catch ptr @_ZTIi

// A try in a handler is in no try body: its rethrow leaves the function.
// The terminate pad can come before the rethrow, so check only that nothing
// resumes.
// CHECK-LABEL: define {{.*}}@_Z13handlerNestedi(
// CHECK-NOT: resume
// CHECK: invoke void @__cxa_rethrow()
// CHECK-NOT: resume
// CHECK: {{^}$}}

// Outside a noexcept function, the rethrow leaves the function.
// CHECK-LABEL: define {{.*}}@_Z8mayThrowi(
// CHECK: invoke void @__cxa_rethrow()
// CHECK: resume
