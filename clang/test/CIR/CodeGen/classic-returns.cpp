// -fclangir-classic-returns sends every return of a function through one
// return block at the end of the function, as classic CodeGen does, and lays
// a terminate landing pad out after everything else.

// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -fclangir-mem2reg \
// RUN:   -fclangir-classic-returns -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=FIX
// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -fclangir-mem2reg -emit-llvm \
// RUN:   %s -o - | FileCheck %s --check-prefix=DEFAULT

void f(int);
void g();

extern "C" void two_returns(int a) {
  if (a == 1) {
    f(1);
    return;
  }
  f(a);
}
// FIX-LABEL: define {{.*}} @two_returns(
// FIX-COUNT-1: ret void
// FIX-NEXT:  }
// DEFAULT-LABEL: define {{.*}} @two_returns(
// DEFAULT-COUNT-2: ret void

extern "C" void no_throw(int a) noexcept {
  if (a)
    g();
  f(a);
}
// The terminate landing pad is the last block.
// FIX-LABEL: define {{.*}} @no_throw(
// FIX:       ret void
// FIX:       landingpad
// FIX-NEXT:  catch ptr null
// FIX:       call void @__clang_call_terminate(
// FIX-NEXT:  unreachable
// FIX-NEXT:  }
