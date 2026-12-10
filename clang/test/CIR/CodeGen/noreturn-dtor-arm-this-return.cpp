// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi24 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi24 -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi24 -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM

// A temporary whose destructor does not return, as in `LOG(FATAL) << x;`
// followed by a return. On 32-bit ARM the destructor returns `this`, so the
// call has a result. Its placeholder value must be built before the
// unreachable: built in the dead block after it, it ended up after the branch
// that the return statement put there, and CIR verification failed with
// "operation with block successors must terminate its parent block".

struct Fatal {
  Fatal();
  [[noreturn]] ~Fatal();
  Fatal &operator<<(int);
};

int h(int c) {
  Fatal() << c;
  return 0;
}

int g(char c) {
  switch (c) {
  case 'v':
    return 1;
  default:
    Fatal() << c;
    return 0;
  }
}

// CIR-LABEL: cir.func {{.*}} @_Z1hi(
// CIR: cir.call @_ZN5FatalD1Ev(%{{.*}}) nothrow : (!cir.ptr<!rec_Fatal>) -> !cir.ptr<!rec_Fatal>
// CIR-NEXT: cir.unreachable
// CIR-NEXT: }

// LLVM-LABEL: define {{.*}} @_Z1hi(
// LLVM: call {{.*}} @_ZN5FatalD1Ev(
// LLVM-NEXT: unreachable
// LLVM-LABEL: define {{.*}} @_Z1gc(
// LLVM: call {{.*}} @_ZN5FatalD1Ev(
// LLVM-NEXT: unreachable
