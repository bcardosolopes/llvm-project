// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-structured-inline='policy=slot-a remarks=true' \
// RUN:   -o %t.out.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: cir-translate --cir-to-llvmir %t.out.cir -o - | FileCheck %s
//
// Lowering turns only a plain `cir.call` of a `__builtin_coro_*` function
// into an LLVM coroutine intrinsic. At a call that may unwind, the inlined
// call would have to unwind too, so a callee that calls such a builtin stays
// a call there.

struct Handle {
  void *ptr;
  __attribute__((always_inline)) void resume() const {
    __builtin_coro_resume(ptr);
  }
};
struct G {
  ~G();
};

// REMARK: remark: [CIR-PASS-MISSED:cir-structured-inline] kept _ZNK6Handle6resumeEv: builtin call that may unwind
// CHECK-NOT: {{call|invoke}} void @__builtin_coro_resume
// CHECK-LABEL: define {{.*}} @_ZNK6Handle6resumeEv(
// CHECK: call void @llvm.coro.resume(
// CHECK-LABEL: define {{.*}} @_Z4step6Handle(
// CHECK: invoke void @_ZNK6Handle6resumeEv(
void step(Handle h) {
  try {
    G g;
    h.resume();
  } catch (...) {
  }
}
